//
// StartGate.h
// AES67 Linux audio
//
// When a stream may start to play, and with how much waiting. It is asked once
// for each period of the card's while the stream does not play, and goes
// through four phases:
//
//   Empty      a period's worth has to come in first
//   Measuring  the stream is read for nothing, at the rate it will be played
//              at, for 50 ms, and what waits is averaged
//   Filling    what the average was short of the target is left in the ring
//   Ready      it starts as soon as there is something to play from
//
// On average, because one look at it says little: whole packets come, and
// threads wake late. To wait for a look that finds the target reached, each time
// anew, may take for ever: the highest look so far is what the level would be
// brought down to.
//
// What was held up somewhere comes all at once, and starting in the middle of
// that would keep the rest of it as delay, so then it is measured anew. Not
// for ever: a sender whose packets always come in bursts is one to play too.
//
#pragma once

#include "LevelWatch.h"

#include <algorithm>
#include <cstddef>

namespace AES67::LinuxAudio {

class StartGate {
public:
    struct Step {
        size_t leaveOut{0};  ///< frames to read for nothing now
        bool start{false};   ///< and then play
    };

    /// How often a burst makes it measure anew before one start.
    static constexpr size_t kMostBursts = 10;

    /// `block` is a period in the stream's frames, `left` what the ring has
    /// after a read when the target is kept.
    StartGate(const CardFormat& card, size_t block, size_t left)
        : looks_(std::max(LevelWatch::settlePeriods(card), kFewestLooks)),
          block_(static_cast<double>(block)),
          left_(static_cast<double>(left)) {}

    /// The periods it looks for before it starts, at the most without a burst.
    size_t looks() const { return looks_; }

    /// `above` is how much more than the target waits.
    Step next(double above) {
        if (phase_ == Phase::Empty) return above < -block_ ? Step{} : measureFrom(above);
        if (above > block_ + left_ && bursts_ < kMostBursts) {
            ++bursts_;
            return measureFrom(above);
        }
        if (phase_ == Phase::Measuring) {
            sum_ += above;
            if (++seen_ < looks_) return leaveOut(block_);
            const double mean = sum_ / static_cast<double>(looks_);
            seen_ = 0;
            phase_ = mean < 0.0 ? Phase::Filling : Phase::Ready;
            owed_ = std::max(-mean, 0.0);
            // What is too much goes at once, and never more than there is.
            if (mean >= 0.0 && above - mean >= -left_) return start(mean);
        }
        if (phase_ == Phase::Filling) {
            const double now = std::min(owed_, block_);
            owed_ -= now;
            if (owed_ <= 0.0) phase_ = Phase::Ready;
            return leaveOut(block_ - now);
        }
        if (above >= -left_) return start(0.0);
        // Between two bursts it may be less. When it stays so, nobody sends.
        if (++seen_ >= looks_) phase_ = Phase::Empty;
        return leaveOut(block_);
    }

private:
    enum class Phase { Empty, Measuring, Filling, Ready };

    /// With periods so long that 50 ms are one or two of them.
    static constexpr size_t kFewestLooks = 4;

    static Step leaveOut(double frames) { return {static_cast<size_t>(frames), false}; }

    /// From a period below the target, where the next one brings it.
    Step measureFrom(double above) {
        phase_ = Phase::Measuring;
        seen_ = 0;
        sum_ = 0.0;
        return leaveOut(above + block_);
    }

    Step start(double tooMuch) {
        phase_ = Phase::Empty;
        bursts_ = 0;
        return {static_cast<size_t>(tooMuch), true};
    }

    size_t looks_;
    double block_;
    double left_;
    Phase phase_{Phase::Empty};
    size_t seen_{0};     ///< looks in this phase
    size_t bursts_{0};   ///< since it last started
    double sum_{0.0};    ///< of what was above the target
    double owed_{0.0};   ///< what still has to be left in the ring
};

}  // namespace AES67::LinuxAudio
