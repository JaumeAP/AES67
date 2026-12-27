//
// PTPLockedOffset.h
// AES67 Core
//
// An offset from a master, how steady it is, and whether it is locked: what one
// thread measures and others read without waiting, the audio ones included.
//
// The three are separate atomics, and it is their order that keeps an offset
// from being read under the lock of another one. A clock that was set moves the
// offset by seconds or by decades, so the two together would be a time that
// never was. The lock goes before the offset it was for and comes after the one
// it is for, and a reader asks for it on both sides of the offset. That order is
// written here and nowhere else.
//
// It holds because whoever publishes says at least once that it is not locked
// between two offsets that are not of the same clock (PTPOffsetTracker does).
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
    void publish(int64_t offsetNs, std::optional<int64_t> deviationNs, bool locked) {
        const uint32_t changes = changes_.load(std::memory_order_relaxed);
        const bool changed = isLocked(changes) != locked;
        if (changed && !locked) changes_.store(changes + 1, std::memory_order_release);
        offsetNs_.store(offsetNs, std::memory_order_release);
        deviationNs_.store(deviationNs.value_or(kUnknown), std::memory_order_release);
        if (changed && locked) changes_.store(changes + 1, std::memory_order_release);
    }

    void clear() { publish(0, std::nullopt, false); }

    bool locked() const { return isLocked(changes_.load(std::memory_order_acquire)); }

    /// The offset if it is locked, and nothing if it is not. This is the one to
    /// tell a time with.
    std::optional<int64_t> lockedOffsetNs() const {
        const uint32_t before = changes_.load(std::memory_order_acquire);
        if (!isLocked(before)) return std::nullopt;
        const int64_t offset = offsetNs();
        // The same lock, and not another one won in the meantime.
        if (changes_.load(std::memory_order_acquire) != before) return std::nullopt;
        return offset;
    }

    /// The last one measured, locked or not: to show.
    int64_t offsetNs() const { return offsetNs_.load(std::memory_order_acquire); }

    /// The standard deviation of the measured offsets around that one, or
    /// nothing while there are too few to have one.
    std::optional<int64_t> deviationNs() const {
        const int64_t deviation = deviationNs_.load(std::memory_order_acquire);
        if (deviation == kUnknown) return std::nullopt;
        return deviation;
    }

private:
    static constexpr int64_t kUnknown = -1;  // no deviation is negative
    static constexpr bool isLocked(uint32_t changes) { return changes % 2 != 0; }

    std::atomic<int64_t> offsetNs_{0};
    std::atomic<int64_t> deviationNs_{kUnknown};
    std::atomic<uint32_t> changes_{0};  ///< locks won and lost: odd while locked
};

}  // namespace AES67
