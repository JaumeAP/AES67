#include "RateLoop.h"

#include <algorithm>
#include <cmath>

namespace AES67::LinuxAudio {
namespace {

constexpr double kFilterSeconds = 1.0;
constexpr double kSlow = 0.02;   // rad/s
constexpr double kQuick = 0.1;

/// Further off than this, besides what one step of the level explains, and the
/// loop is quick again: a clock that stepped or a card that was held up, not
/// drift.
constexpr double kFarSeconds = 0.001;

/// Becoming quicker takes this long, because the proportional part grows with
/// it and would move the pitch at one blow.
constexpr double kQuickenSeconds = 5.0;

}  // namespace

RateLoop::RateLoop(double rate, double target, double step)
    : rate_(rate), target_(target), far_(kFarSeconds * rate + step / 2.0), omega_(kQuick) {}

void RateLoop::restart() {
    halfFiltered_ = 0.0;
    error_ = 0.0;
    age_ = 0.0;
    omega_ = kQuick;
}

double RateLoop::update(double waiting, double seconds) {
    age_ += seconds;
    // The filter starts as the mean of what it has seen, so that the first
    // value, wherever in a packet it fell, is not taken for the level. Twice
    // over, because the level steps by part of a packet every few seconds and
    // one stage alone would turn each step into a corner of the pitch.
    const double weight = std::min(1.0, seconds / std::min(age_, kFilterSeconds));
    halfFiltered_ += (waiting - target_ - halfFiltered_) * weight;
    error_ += (halfFiltered_ - error_) * weight;
    if (std::abs(error_) > far_) age_ = std::min(age_, 2.0 / kQuick);

    const double wantedOmega = std::clamp(2.0 / age_, kSlow, kQuick);
    if (wantedOmega > omega_) {
        omega_ += (wantedOmega - omega_) * std::min(1.0, seconds / kQuickenSeconds);
    } else {
        omega_ = wantedOmega;
    }

    const double proportional = 2.0 * omega_ * error_ / rate_;
    const double drift = std::clamp(drift_ + omega_ * omega_ * error_ / rate_ * seconds,
                                    -kMostCorrection, kMostCorrection);
    // No winding up: while the output is at its limit the integral only moves
    // away from it.
    const double wanted = drift + proportional;
    if (std::abs(wanted) < kMostCorrection || std::abs(drift) < std::abs(drift_)) drift_ = drift;
    return std::clamp(drift_ + proportional, -kMostCorrection, kMostCorrection);
}

}  // namespace AES67::LinuxAudio
