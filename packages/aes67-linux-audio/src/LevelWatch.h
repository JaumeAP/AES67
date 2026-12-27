//
// LevelWatch.h
// AES67 Linux audio
//
// Tells what is waiting too high for good from what is so for a moment. A
// thread that was held up and now catches up does so well within 50 ms, so
// nothing is done about a level before it has been the same for that long.
//
// It is asked once for each period of the card's.
//
#pragma once

#include "AudioCard.h"

#include <cstddef>

namespace AES67::LinuxAudio {

class LevelWatch {
public:
    /// What a ring holds besides its packets, for a thread that is late.
    static constexpr double kMarginSeconds = 0.004;

    /// How much more than its target a level may be before it is worth an
    /// interruption to bring it down.
    static constexpr double kMostExtraSeconds = 0.010;

    /// `highest` is the level that is too high.
    LevelWatch(const CardFormat& card, double highest)
        : highest_(highest),
          periods_(1 + static_cast<size_t>(kSettleSeconds * card.rate) / card.period) {}

    /// Whether the level has been too high for long enough.
    bool tooHigh(double level) {
        over_ = level > highest_ ? over_ + 1 : 0;
        return over_ >= periods_;
    }

    /// Whether it has been calm for long enough; the count then starts again.
    bool settled(bool calm) {
        calm_ = calm ? calm_ + 1 : 0;
        if (calm_ < periods_) return false;
        calm_ = 0;
        return true;
    }

private:
    static constexpr double kSettleSeconds = 0.050;

    double highest_;
    size_t periods_;
    size_t over_{0};  ///< periods in a row
    size_t calm_{0};
};

}  // namespace AES67::LinuxAudio
