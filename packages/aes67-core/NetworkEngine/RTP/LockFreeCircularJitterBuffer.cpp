#include "LockFreeCircularJitterBuffer.h"
#include <algorithm>
#include <chrono>
#include <cstring>

namespace AES67 {

// Round up to the next power of 2.
// If v is already a power of 2 it is returned unchanged.
// Handles the full size_t range safely.
size_t LockFreeCircularJitterBuffer::nextPowerOf2(size_t v) {
    if (v == 0) return 1;
    // If already a power of 2, return as-is
    if ((v & (v - 1)) == 0) return v;
    // Standard bit-twiddling round-up
    --v;
    v |= v >> 1;
    v |= v >> 2;
    v |= v >> 4;
    v |= v >> 8;
    v |= v >> 16;
    if constexpr (sizeof(size_t) > 4) {
        v |= v >> 32;
    }
    return v + 1;
}

LockFreeCircularJitterBuffer::LockFreeCircularJitterBuffer(size_t depth)
    : bufferSize_(nextPowerOf2(std::clamp(depth, MIN_BUFFER_SIZE, MAX_BUFFER_SIZE)))
    , positionMask_(bufferSize_ - 1)
    , buffer_(bufferSize_)
    , packetPool_(bufferSize_)
{
    // Initialize the buffer slots (they start as EMPTY by default via LockFreeBufferPacket ctor,
    // but we make it explicit for clarity and to ensure relaxed-ordered visibility)
    for (size_t i = 0; i < bufferSize_; ++i) {
        buffer_[i].state.store(SlotState::EMPTY, std::memory_order_relaxed);
    }
}

LockFreeCircularJitterBuffer::~LockFreeCircularJitterBuffer() = default;

bool LockFreeCircularJitterBuffer::addPacket(const uint8_t* packetData, size_t packetLength,
                                          uint64_t position, uint64_t presentationTime,
                                          uint64_t playing) {
    // Get the buffer index based on the position
    size_t index = getIndex(position);
    LockFreeBufferPacket& slot = buffer_[index];

    // Try to atomically transition from EMPTY to WRITING
    // This gives us exclusive write access to the slot
    SlotState expected = SlotState::EMPTY;
    bool replaces = false;
    if (!slot.state.compare_exchange_strong(expected, SlotState::WRITING,
                                            std::memory_order_acquire,
                                            std::memory_order_relaxed)) {
        // Slot is not empty (either WRITING, READY, or READING). A packet
        // whose turn has passed can be written over: this thread is the only
        // one that writes a position, so reading it here is reading our own,
        // and taking the slot is still a compare-and-swap, which the reader
        // loses or wins whole.
        replaces = expected == SlotState::READY &&
                   slot.position.load(std::memory_order_relaxed) < playing &&
                   slot.state.compare_exchange_strong(expected, SlotState::WRITING,
                                                      std::memory_order_acquire,
                                                      std::memory_order_relaxed);
        if (!replaces) {
            // We cannot write to it, so drop this packet
            droppedPackets_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
    }

    // We now have exclusive write access (state is WRITING)
    // No reader can access this slot until we transition to READY

    // Limit the amount of data copied to fit in the buffer
    size_t copySize = std::min(packetLength, sizeof(slot.data));

    // Copy the data (safe because state is WRITING)
    std::memcpy(slot.data, packetData, copySize);

    // Update metadata fields (no memory ordering needed here - state transition handles it)
    slot.length.store(copySize, std::memory_order_relaxed);
    slot.position.store(position, std::memory_order_relaxed);
    slot.presentationTime.store(presentationTime, std::memory_order_relaxed);

    // Get current time for arrival time tracking
    auto now = std::chrono::high_resolution_clock::now();
    uint64_t arrivalTime = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count();
    slot.arrivalTime.store(arrivalTime, std::memory_order_relaxed);

    // Count the packet BEFORE publishing the slot, not after. Every consumer
    // decrement happens after a successful READY -> READING transition, so if
    // the slot became visible first the consumer could take it in the gap and
    // decrement a counter still holding zero -- validPackets_ is a size_t, so
    // that wraps to SIZE_MAX and getBufferedPacketCount() reports a full
    // buffer until the producer closes the window. Counting first can only
    // ever overcount by the packets in flight, which costs a consumer CAS that
    // fails and returns false. One that replaces another was counted already.
    totalPackets_.fetch_add(1, std::memory_order_relaxed);
    if (!replaces) validPackets_.fetch_add(1, std::memory_order_relaxed);

    // Transition from WRITING to READY with release semantics
    // This makes all the data writes visible to readers
    slot.state.store(SlotState::READY, std::memory_order_release);

    return true;
}

bool LockFreeCircularJitterBuffer::getNextPacket(uint8_t* outputBuffer, size_t bufferSize,
                                                 size_t& outputLength,
                                                 uint64_t& presentationTime,
                                                 uint64_t position) {
    // Get the buffer index based on the position
    size_t index = getIndex(position);
    LockFreeBufferPacket& slot = buffer_[index];

    // Try to atomically transition from READY to READING
    // This gives us exclusive read access to the slot
    SlotState expected = SlotState::READY;
    if (!slot.state.compare_exchange_strong(expected, SlotState::READING,
                                            std::memory_order_acquire,
                                            std::memory_order_relaxed)) {
        // Slot is not READY (either EMPTY, WRITING, or already READING)
        return false;
    }

    // We now have exclusive read access (state is READING)
    // The writer cannot modify this slot until we transition to EMPTY

    // Load the position with acquire to ensure we see all writes
    uint64_t storedPosition = slot.position.load(std::memory_order_acquire);

    if (storedPosition > position) {
        // The writer is a whole buffer ahead and this packet's turn is still
        // to come. Put it back as it was, count and all.
        slot.state.store(SlotState::READY, std::memory_order_release);
        return false;
    }

    // Check if it matches the position asked for
    if (storedPosition != position) {
        // Wrong packet in this slot (stale from a previous wrap-around).
        // The slot held a valid packet that was counted in validPackets_,
        // so we must decrement before releasing the slot back to EMPTY.
        slot.state.store(SlotState::EMPTY, std::memory_order_release);
        validPackets_.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }

    // Load the length
    size_t storedLength = slot.length.load(std::memory_order_acquire);

    // Check if output buffer is large enough
    if (storedLength > bufferSize) {
        // Can't use this packet - release the slot back to EMPTY
        slot.state.store(SlotState::EMPTY, std::memory_order_release);
        validPackets_.fetch_sub(1, std::memory_order_relaxed);
        return false;
    }

    // Copy data to output buffer (safe because state is READING)
    std::memcpy(outputBuffer, slot.data, storedLength);
    outputLength = storedLength;
    presentationTime = slot.presentationTime.load(std::memory_order_acquire);

    // Transition from READING to EMPTY with release semantics
    // This makes the slot available for writing again
    slot.state.store(SlotState::EMPTY, std::memory_order_release);

    // Update statistics
    validPackets_.fetch_sub(1, std::memory_order_relaxed);

    return true;
}

size_t LockFreeCircularJitterBuffer::getBufferedPacketCount() const {
    return validPackets_.load(std::memory_order_acquire);
}

void LockFreeCircularJitterBuffer::reset() {
    // Reset all slots to EMPTY state
    for (size_t i = 0; i < bufferSize_; ++i) {
        buffer_[i].state.store(SlotState::EMPTY, std::memory_order_release);
    }

    // Reset statistics
    totalPackets_.store(0, std::memory_order_relaxed);
    droppedPackets_.store(0, std::memory_order_relaxed);
    validPackets_.store(0, std::memory_order_relaxed);
}

} // namespace AES67