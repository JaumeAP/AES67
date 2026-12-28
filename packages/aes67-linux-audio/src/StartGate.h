//
// StartGate.h
// AES67 Linux audio
//
// When a stream may start to play, and with how much waiting. What was held up
// somewhere comes all at once, and starting in the middle of that would keep
// the rest of it as delay. So the stream is first read for nothing, at the rate
// it will be played at, until what waits has been about the same for 50 ms, and
// then what waited on average is made the target.
//
// On average, because one look at it says little: whole packets come, and
// threads wake late. To wait for a look that finds the target reached, each time
// anew, may take for ever: the highest look so far is what the level would be
// brought down to.
//
// It is asked once for each period of the card's while the stream does not play.
//
#pragma once

#include "LevelWatch.h"

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace AES67::LinuxAudio {

class StartGate {
public:
    struct Step {
        size_t leaveOut;  ///< frames to read for nothing now
        bool start;       ///< and then play
    };

    /// `block` is a period in the stream's frames, `left` what the ring has
    /// after a read, which is how much a late thread may move the level by.
    StartGate(const CardFormat& card, size_t block, size_t left)
        : periods_(LevelWatch::settlePeriods(card)),
          block_(static_cast<double>(block)),
          left_(static_cast<double>(left)) {}

    /// `above` is how much more than the target waits.
    Step next(double above) {
        if (above > block_ + left_ + added_) {
            reset();  // what was held up comes all at once
            return {static_cast<size_t>(above), false};
        }
        if (seen_ == 0) {
            // Until the next time a period comes in. To wait for the target
            // itself would let the ring go a period above it, and RingGuard
            // has no room for that with a long one.
            if (above < -block_) return {0, false};
            see(0.0);
            return {static_cast<size_t>(above + block_), false};
        }
        if (above < -left_) {
            reset();  // nobody sends any more
            return {0, false};
        }
        see(above);
        const double mean = sum_ / static_cast<double>(seen_) + added_;
        if (seen_ < periods_) return {static_cast<size_t>(block_), false};
        if (mean < 0.0 && !filled_) {
            // So much of a period is not left out, and there is that much more.
            // Only what is missing: a whole long one would overrun the ring.
            const double missing = std::ceil(std::min(-mean, block_));
            added_ += missing;
            filled_ = missing < block_;
            return {static_cast<size_t>(block_ - missing), false};
        }
        reset();
        return {static_cast<size_t>(std::max(mean, 0.0)), true};
    }

private:
    void reset() {
        seen_ = 0;
        sum_ = 0.0;
        added_ = 0.0;
        filled_ = false;
    }
    void see(double above) {
        sum_ += above - added_;
        ++seen_;
    }

    size_t periods_;
    double block_;
    double left_;
    size_t seen_{0};     ///< periods in a row
    double sum_{0.0};    ///< of what was above, without what was added since
    double added_{0.0};  ///< by leaving less out than came
    bool filled_{false};  ///< what was missing is there
};

}  // namespace AES67::LinuxAudio
