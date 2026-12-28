//
// PTPLockedOffset.h
// AES67 Core
//
// An offset from a master, how steady it is, and whether it is locked: what one
// thread measures and others read without waiting, the audio ones included.
//
// The values are separate atomics, and it is their order that keeps an offset
// from being read under a lock that was not for it. A clock that was set moves
// the offset by seconds or by decades, so the two together would be a time that
// never was. What an offset is good for goes down before the offset is stored
// and up after it, and a reader asks for it on both sides of the offset. That
// order is written here and nowhere else.
//
// So whatever is read as locked was published as locked, and whatever is read
// as beyond doubt was published as that. It does not say which of two offsets
// published one after the other it is, nor that a reader sees every loss of the
// lock: one that looks less often than the lock changes can miss it.
//
// One writer at a time, any number of readers.
//
#pragma once

#include <atomic>
#include <cstdint>
#include <optional>

namespace AES67 {

class PTPLockedOffset {
public:
    struct Reading {
        /// The last one measured, locked or not.
        int64_t offsetNs{0};
        /// The standard deviation of the measured offsets around that one, or
        /// nothing while there are too few to have one.
        std::optional<int64_t> deviationNs;
        bool locked{false};
        /// Locked, but the last measurement, or the last few when they come
        /// often, is of another offset: it was held up, or a clock was set.
        /// Never without a lock.
        bool inDoubt{false};
    };

    /// The doubt of one that is not locked is not kept.
    void publish(const Reading& reading) {
        const uint32_t before = state_.load(std::memory_order_relaxed);
        const uint32_t worth = !reading.locked ? kUnlocked : reading.inDoubt ? kInDoubt : kSure;
        const uint32_t after = (before / kWorths + 1) * kWorths + worth;
        if (worth < worthOf(before)) state_.store(after, std::memory_order_release);
        offsetNs_.store(reading.offsetNs, std::memory_order_release);
        deviationNs_.store(reading.deviationNs.value_or(kUnknown), std::memory_order_release);
        if (worth > worthOf(before)) state_.store(after, std::memory_order_release);
    }

    void clear() { publish(Reading{}); }

    /// Everything at once, to show or to pass on.
    Reading read() const {
        Reading reading;
        // What it was good for may change while it is read. Then it is read
        // again: that is once a Sync at most, so the second time holds. One
        // that never did would be no lock, and nobody waits for it here.
        for (int tries = 0; tries < 3; ++tries) {
            const uint32_t state = state_.load(std::memory_order_acquire);
            reading.offsetNs = offsetNs_.load(std::memory_order_acquire);
            const int64_t deviation = deviationNs_.load(std::memory_order_acquire);
            reading.deviationNs.reset();
            if (deviation != kUnknown) reading.deviationNs = deviation;
            // The same lock, and not another one won in the meantime.
            if (state_.load(std::memory_order_acquire) != state) continue;
            reading.locked = worthOf(state) != kUnlocked;
            reading.inDoubt = worthOf(state) == kInDoubt;
            break;
        }
        return reading;
    }

    bool locked() const { return worthOf(state_.load(std::memory_order_acquire)) != kUnlocked; }

    /// The offset if it is locked and beyond doubt, and nothing if it is not.
    /// This is the one to take a time from that is then counted on from.
    std::optional<int64_t> lockedOffsetNs() const {
        const Reading reading = read();
        if (!reading.locked || reading.inDoubt) return std::nullopt;
        return reading.offsetNs;
    }

    /// The last one measured, locked or not: to show.
    int64_t offsetNs() const { return offsetNs_.load(std::memory_order_acquire); }

private:
    static constexpr int64_t kUnknown = -1;  // no deviation is negative

    // What the offset is good for, from least to most.
    static constexpr uint32_t kUnlocked = 0;
    static constexpr uint32_t kInDoubt = 1;
    static constexpr uint32_t kSure = 2;
    static constexpr uint32_t kWorths = 4;  // a power of two, for when it wraps
    static constexpr uint32_t worthOf(uint32_t state) { return state % kWorths; }

    std::atomic<int64_t> offsetNs_{0};
    std::atomic<int64_t> deviationNs_{kUnknown};
    std::atomic<uint32_t> state_{kUnlocked};  ///< kWorths times the changes so far, and the worth
};

}  // namespace AES67
