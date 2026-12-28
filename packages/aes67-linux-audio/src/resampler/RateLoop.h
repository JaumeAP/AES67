//
// RateLoop.h
// AES67 Linux audio
//
// How much faster or slower than its nominal rate a stream has to be read, so
// that what waits between the network's clock and the card's stays the same.
//
// What waits grows by the difference of the two clocks, so the loop is a
// proportional and an integral part on how far it is from its target: the
// integral ends up being the drift itself, and the level goes back to the
// target instead of settling beside it. Critically damped, it comes back
// without going past.
//
// Slow on purpose. Every movement of the ratio is a movement of the pitch, and
// what is measured jumps by a packet or a card's period at a time: four filters
// of 6.7 seconds each in front and a natural frequency of 0.006 rad/s leave
// very little of it. It starts 17 times quicker, filters and all, to find the
// drift before the level has gone far, and slows down as 2 / t.
//
// Such a loop would let the level go 600 frames before it had made good for a
// clock that steps 200 ppm, and a short ring holds 192. So how far off the level
// is, is also asked of a mean over a second only, and the further, the quicker
// the loop becomes again. A step costs some seconds of moving pitch then, and
// not an interruption.
//
#pragma once

#include <array>
#include <cstddef>

namespace AES67::LinuxAudio {

class RateLoop {
public:
    /// Two crystals at their worst are within 200 ppm of each other. The rest
    /// is to come back from a step.
    static constexpr double kMostCorrection = 1000e-6;

    /// What the level as it is measured, once a period, moves by when one clock
    /// has slipped past the other: what packet and period have in common, in the
    /// stream's frames. 16 for packets of 48 and periods of 256, and a whole
    /// packet when the period is a number of them.
    static double stepFor(size_t packet, unsigned rate, size_t period, unsigned cardRate);

    /// The frames the level's mean goes from its target at most when a clock
    /// steps 200 ppm, the two crystals changing places. What it is measured to be
    /// (Tests/TestRateLoop.cpp), rounded up: the loop turns quick later when the
    /// level's own steps are larger.
    static double furthest(double rate, double step) { return 0.0015 * rate + 1.15 * step; }

    /// `rate` is the frames a second that `waiting` and the target count, and
    /// `step` what stepFor() gives.
    RateLoop(double rate, double target, double step);

    /// `waiting` frames were there, `seconds` after the last time. Gives the
    /// correction to read with: above 0, faster.
    double update(double waiting, double seconds);

    /// Starts again, keeping the drift it knows.
    void restart();

    double target() const { return target_; }

    /// The drift found, in ppm: how much faster the stream's clock runs than
    /// the card's.
    double driftPpm() const { return drift_ * 1e6; }

private:
    double rate_;
    double target_;
    double calm_;   ///< how far off the level may be for the loop to stay slow
    double omega_;  ///< the natural frequency at the moment, in rad/s
    std::array<double, 4> stages_{};  ///< how far off the level is, filtered
    double near_{0.0};                ///< the same over the last second
    double drift_{0.0};
    double age_{0.0};
};

}  // namespace AES67::LinuxAudio
