#include "RateLoop.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace AES67::LinuxAudio {
namespace {

/// Both in rad/s. The slower, the less of what is measured gets into the pitch,
/// but the further a drift that changes moves the level: at 0.006, 1 ppm a
/// minute is 22 frames.
constexpr double kSlow = 0.006;
constexpr double kQuick = 0.1;

/// The loop's frequency times its age: it always has seen for long enough what
/// it goes by. Less, and it is slow before it knows the drift, and has to turn
/// quick again some minutes later; more, and the pitch takes longer to rest.
constexpr double kTurn = 2.0;

/// The time of each filter times the loop's own frequency, so that they get
/// slower with it: 0.4 s when it is quick and 6.7 s when it is slow. The four
/// take 2 * 4 * 0.04 rad from the phase the loop has to spare, which is little.
constexpr double kFilterTurn = 0.04;

/// Whether the level is far off is asked of a mean this short. The slow
/// filters know it 27 seconds late, and at 200 ppm that is 256 frames.
constexpr double kNearSeconds = 1.0;

/// What the level may be off by without the loop turning quicker, besides one
/// step of it: 10 frames at 48 kHz, for a crystal that warms up.
constexpr double kCalmSeconds = 0.0002;

/// And this much further off it is as quick as at the start. In between it is
/// so in proportion: all at once, 20 ppm would be answered with 60 too many.
/// The two together leave more than half of a ring's 4 ms to the quick loop.
constexpr double kFarSeconds = 0.0005;

/// Becoming quicker takes this long, because the proportional part grows with
/// it and would move the pitch at one blow. The level goes on moving in the
/// meantime, 10 frames a second at 200 ppm, so not longer.
constexpr double kQuickenSeconds = 3.0;

/// What comes of the four above when a clock steps 200 ppm, as measured
/// (Tests/TestRateLoop.cpp) and rounded up: how far the level goes, and how much
/// further for each frame of its own steps, which make the loop turn quick
/// later. To be measured again when one of the four changes.
constexpr double kFurthestSeconds = 0.0015;
constexpr double kFurthestPerStep = 1.15;

}  // namespace

double RateLoop::stepFor(size_t packet, unsigned rate, size_t period, unsigned cardRate) {
    // Both in parts of a frame that come out whole.
    const uint64_t whole = uint64_t{packet} * cardRate;
    const uint64_t advance = uint64_t{period} * rate;
    const double periodSeconds = static_cast<double>(period) / cardRate;
    double step = 0.0;
    // Every so many periods the level is measured nearly at the same place of a
    // packet again. Then it takes one of so many values, and goes on to the
    // next in the time the small difference takes to add up to one: for ever
    // when there is none, and in less than a second the mean sees little of it.
    for (uint64_t every = 1;; ++every) {
        const double apart = static_cast<double>(whole) / static_cast<double>(every);
        if (apart <= step) break;
        const uint64_t past = every * advance % whole;
        const uint64_t slip = std::min(past, whole - past);
        if (slip == 0) {
            step = apart;
            break;
        }
        const double seconds =
            apart / static_cast<double>(slip) * static_cast<double>(every) * periodSeconds;
        step = std::max(step, apart * seconds / (seconds + kNearSeconds));
    }
    return step / cardRate;
}

double RateLoop::furthest(double rate, double step) {
    return kFurthestSeconds * rate + kFurthestPerStep * step;
}

RateLoop::RateLoop(double rate, double target, double step)
    : rate_(rate), target_(target), calm_(kCalmSeconds * rate + step), omega_(kQuick) {}

void RateLoop::restart() {
    stages_.fill(0.0);
    near_ = 0.0;
    age_ = 0.0;
    omega_ = kQuick;
}

double RateLoop::update(double waiting, double seconds) {
    age_ += seconds;
    double error = waiting - target_;

    near_ += (error - near_) * std::min(1.0, seconds / std::min(age_, kNearSeconds));
    const double beyond = std::abs(near_) - calm_;
    if (beyond > 0.0) {
        age_ = std::min(age_, kTurn / (kQuick * std::min(1.0, beyond / (kFarSeconds * rate_))));
    }

    // The filter starts as the mean of what it has seen, so that the first
    // value, wherever in a packet it fell, is not taken for the level. Four
    // times over, because the level steps by part of a packet every few seconds
    // and is measured by threads that wake late: of what moves once a second
    // each stage leaves a 2.7th when the loop is quick and a 42nd when slow.
    const double weight = std::min(1.0, seconds / std::min(age_, kFilterTurn / omega_));
    for (double& stage : stages_) {
        stage += (error - stage) * weight;
        error = stage;
    }

    const double wantedOmega = std::clamp(kTurn / age_, kSlow, kQuick);
    if (wantedOmega > omega_) {
        omega_ += (wantedOmega - omega_) * std::min(1.0, seconds / kQuickenSeconds);
    } else {
        omega_ = wantedOmega;
    }

    const double proportional = 2.0 * omega_ * error / rate_;
    const double drift = std::clamp(drift_ + omega_ * omega_ * error / rate_ * seconds,
                                    -kMostCorrection, kMostCorrection);
    // No winding up: while the output is at its limit the integral only moves
    // away from it.
    const double wanted = drift + proportional;
    if (std::abs(wanted) < kMostCorrection || std::abs(drift) < std::abs(drift_)) drift_ = drift;
    return std::clamp(drift_ + proportional, -kMostCorrection, kMostCorrection);
}

}  // namespace AES67::LinuxAudio
