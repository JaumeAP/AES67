//
// RingsInStep.h
// AES67 core
// Keeps the rings that one reader reads side by side at the same level.
//
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace AES67::RTP {

/// How much the reader of several rings may take from each of them, and what
/// puts them level again when they are not.
///
/// Whoever writes them writes a block one ring after the other. A reader that
/// looks in the middle of that finds a difference that is gone soon after. One
/// that stays was left by an overrun: the reader made room between two rings,
/// and the later one took what the earlier one had lost. Nothing reads that
/// away, as the same number is read from all, so what a ring has more than the
/// emptiest is dropped.
///
/// What was lost was the newest. All that the emptiest ring held when the
/// difference appeared is from before the gap and in step with the others, so
/// it is read first and the excess dropped after it. A second overrun before
/// then is a difference of its own, seen once this one is gone.
///
/// For the thread that reads them: level() neither allocates, locks nor waits.
class RingsInStep {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    /// A difference that is the same for `patience` is one that stays: longer
    /// than the writing of one block. In time and not in calls, as a reader
    /// that is late makes many at once.
    RingsInStep(std::vector<size_t> channels, std::chrono::steady_clock::duration patience)
        : channels_(std::move(channels)), excess_(channels_.size(), 0), patience_(patience) {}

    /// How often they have been put level.
    uint32_t corrections() const noexcept { return corrections_; }

    /// To be called before each read, which takes from each ring what this
    /// says: what all of them can give at `now`, `wanted` at the most, and
    /// `wanted` when there are none.
    template <typename Rings>
    size_t level(Rings& rings, size_t wanted, TimePoint now) noexcept {
        if (channels_.empty()) return wanted;

        size_t least = emptiest(rings);
        if (!stays_) stays_ = isTheSameFor(patience_, rings, least, now);
        if (stays_ && toGap_ == 0) {
            for (size_t i = 0; i < channels_.size(); ++i) {
                rings[channels_[i]].discard(excess_[i]);
                excess_[i] = 0;
            }
            stays_ = false;
            ++corrections_;
            least = emptiest(rings);
        }
        const size_t frames = std::min(least, wanted);
        toGap_ -= std::min(toGap_, frames);
        return frames;
    }

private:
    template <typename Rings>
    size_t emptiest(const Rings& rings) const noexcept {
        size_t least = SIZE_MAX;
        for (const size_t channel : channels_) least = std::min(least, rings[channel].available());
        return least;
    }

    /// Notes the difference, and since when and where it is when it is new.
    template <typename Rings>
    bool isTheSameFor(std::chrono::steady_clock::duration time, const Rings& rings, size_t least,
                      TimePoint now) noexcept {
        bool even = true;
        bool changed = false;
        for (size_t i = 0; i < channels_.size(); ++i) {
            // Never less than nothing: only this thread takes from them.
            const size_t excess = rings[channels_[i]].available() - least;
            even = even && excess == 0;
            changed = changed || excess != excess_[i];
            excess_[i] = excess;
        }
        if (changed) {
            since_ = now;
            toGap_ = least;
        }
        return !even && now - since_ >= time;
    }

    std::vector<size_t> channels_;
    std::vector<size_t> excess_;   // of each, over the emptiest
    std::chrono::steady_clock::duration patience_;
    TimePoint since_;              // when that was first so
    size_t toGap_{0};              // what is still to be read of before it
    bool stays_{false};
    uint32_t corrections_{0};
};

} // namespace AES67::RTP
