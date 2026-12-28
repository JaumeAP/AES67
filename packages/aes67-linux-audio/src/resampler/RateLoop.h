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
// of 3.3 seconds each in front and a natural frequency of 0.012 rad/s leave
// very little of it. It starts eight times quicker, filters and all, to find
// the drift before the level has gone far, and slows down as 2 / t.
//
#pragma once

#include <array>

namespace AES67::LinuxAudio {

class RateLoop {
public:
    /// Two crystals at their worst are within 200 ppm of each other. The rest
    /// is to come back from a step.
    static constexpr double kMostCorrection = 1000e-6;

    /// `rate` is the frames a second that `waiting` and the target count, and
    /// `step` the frames the level moves by at a time, which is a packet.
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
    double far_;
    double omega_;  ///< the natural frequency at the moment, in rad/s
    std::array<double, 4> stages_{};  ///< how far off the level is, filtered
    double drift_{0.0};
    double age_{0.0};
};

}  // namespace AES67::LinuxAudio
