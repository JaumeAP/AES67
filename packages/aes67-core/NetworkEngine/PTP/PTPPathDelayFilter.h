//
// PTPPathDelayFilter.h
// AES67 Core
//
// The path delay a slave uses: the least of the last kWindow measurements, as
// queueing only ever adds to one and the smallest is the least contaminated.
//
// Freestanding: no clock, no lock, no allocation. One thread at a time.
//
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace AES67 {

class PTPPathDelayFilter {
public:
    /// No network this slave can follow a master over takes a second: light
    /// goes round the Earth seven times in one.
    static constexpr int64_t kMaxDelayNs = 1000000000;
    static constexpr size_t kWindow = 8;

    /// The delay to use from now on. Nothing when `delayNs` is no delay, and is
    /// not kept: a clock set in the middle of an exchange puts half the step
    /// into it.
    std::optional<int64_t> add(int64_t delayNs) {
        if (delayNs < 0 || delayNs > kMaxDelayNs) return std::nullopt;
        history_[next_] = delayNs;
        next_ = (next_ + 1) % kWindow;
        if (count_ < kWindow) ++count_;
        return *std::min_element(history_.begin(),
                                 history_.begin() + static_cast<ptrdiff_t>(count_));
    }

    void clear() {
        next_ = 0;
        count_ = 0;
    }

private:
    std::array<int64_t, kWindow> history_{};
    size_t next_{0};
    size_t count_{0};
};

}  // namespace AES67
