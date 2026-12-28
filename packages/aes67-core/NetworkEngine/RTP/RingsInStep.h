//
// RingsInStep.h
// AES67 core
// Keeps the rings that one reader reads side by side at the same level.
//
#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace AES67::RTP {

/// How much the reader of several rings may take from each of them, and what
/// puts them level again when they are not.
///
/// Whoever writes them writes a block one ring after the other. A reader that
/// looks in the middle of that finds a difference that is gone the next time.
/// One that stays was left by an overrun: the reader made room between two
/// rings, and the later one took what the earlier one had lost. Nothing reads
/// that away, as the same number is read from all, so what a ring has more
/// than the emptiest is dropped.
///
/// For the thread that reads them: level() neither allocates, locks nor waits.
class RingsInStep {
public:
    /// `patience` is how many times in a row the same difference is seen before
    /// it is taken for one that stays: longer than the writing of one block.
    RingsInStep(std::vector<size_t> channels, uint32_t patience)
        : channels_(std::move(channels)),
          excess_(channels_.size(), 0),
          patience_(std::max<uint32_t>(patience, 1)) {}

    const std::vector<size_t>& channels() const noexcept { return channels_; }

    /// How often they have been put level.
    uint32_t corrections() const noexcept { return corrections_; }

    /// To be called before each read. What all of them can give now, `wanted`
    /// at the most, and `wanted` when there are none.
    template <typename Rings>
    size_t level(Rings& rings, size_t wanted) noexcept {
        if (channels_.empty()) return wanted;

        size_t least = SIZE_MAX;
        for (const size_t channel : channels_) {
            least = std::min(least, rings[channel].available());
        }
        bool even = true;
        bool changed = false;
        for (size_t i = 0; i < channels_.size(); ++i) {
            // Never less than nothing: only this thread takes from them.
            const size_t excess = rings[channels_[i]].available() - least;
            even = even && excess == 0;
            changed = changed || excess != excess_[i];
            excess_[i] = excess;
        }

        seen_ = even ? 0 : changed ? 1 : seen_ + 1;
        if (seen_ >= patience_) {
            for (size_t i = 0; i < channels_.size(); ++i) rings[channels_[i]].discard(excess_[i]);
            seen_ = 0;
            ++corrections_;
        }
        return std::min(least, wanted);
    }

private:
    std::vector<size_t> channels_;
    std::vector<size_t> excess_;   // of each, the last time
    uint32_t patience_;
    uint32_t seen_{0};             // times in a row that it was the same
    uint32_t corrections_{0};
};

} // namespace AES67::RTP
