#include "ReferenceLoop.h"

#include "ReferenceMath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace AES67::LinuxPtpd {
namespace {

/// Two edges closer than this are one pulse seen twice.
constexpr int64_t kBounceNs = 1000000;

/// How far from a whole number of seconds two edges may be, per second between
/// them. 100 ppm is more than two crystals can differ by. Once locked the rate
/// is known, and 1 ppm is already more than it changes from one edge to the
/// next: a pulse 20 us late is then a bad pulse and not a new frequency.
constexpr int64_t kCredibleNsps = 100000;
constexpr int64_t kCredibleLockedNsps = 1000;

/// Beyond this the clock is always stepped, however many times it has been.
constexpr int64_t kLargestSlewNs = 2000000;

/// Steps to spend on finding the phase. The first one shows how short a step
/// falls on this clock, the second allows for it; what a third would leave is
/// no smaller, so the rest is slewed.
constexpr int kStepsToFindPhase = 2;

/// A step that falls short by more than this was not measured right.
constexpr int64_t kLargestShortfallNs = 20000000;

/// Bad edges in a row, before a first lock, that put the frequency this clock
/// was found at in doubt.
constexpr int kRejectedToDoubtFrequency = 10;

/// The gains until it locks are the box's: a word clock through a divider is
/// the same kind of reference here as it is there. Once locked they are lower,
/// because here an edge can be lost: a correction meant for one second then
/// lasts two or three, and at the full gain it overshoots the lock window.
constexpr double kProportional = 1.0;
constexpr double kIntegral = 0.5;
constexpr double kProportionalLocked = 0.5;
constexpr double kIntegralLocked = 0.1;

/// A change of frequency reaches the clock up to a quarter of a second after
/// the edge that asked for it, so the second that follows is part one and part
/// the other. Above this, in ns per second, that second measures nothing.
constexpr double kLargestSmallChangeNsps = 500;

/// extraEdges_ at which the input is no pulse per second.
constexpr int kTooManyExtraEdges = 10;

}  // namespace

const char* nameOf(ClockSourceState state) {
    switch (state) {
        case ClockSourceState::Internal: return "internal";
        case ClockSourceState::Waiting: return "waiting";
        case ClockSourceState::External: return "external";
    }
    return "unknown";
}

ReferenceLoop::ReferenceLoop(PulseInput& input, int64_t lockWindowNs, double startFrequency)
    : input_(input), stepsLeft_(kStepsToFindPhase) {
    tuning_.kp = kProportional;
    tuning_.ki = kIntegral;
    tuning_.maxDriftNsps = static_cast<double>(kCredibleNsps);
    tuning_.lockThresholdNs = lockWindowNs;
    servo_.driftNsps =
        std::clamp(startFrequency, -tuning_.maxFreqAdjustNsps, tuning_.maxFreqAdjustNsps);
    status_.available = true;
    status_.driftNsps = servo_.driftNsps;
}

void ReferenceLoop::service(TimePoint now) {
    if (armAt_ && now >= *armAt_) {
        armAt_.reset();
        std::fprintf(stderr, "[ptpd] no reference edge yet: asking the clock for them again\n");
        input_.arm();
    }

    uint64_t edgeNs = 0;
    while (input_.nextEdge(edgeNs)) {
        armAt_.reset();
        const bool steppedBefore = stepped_;
        onEdge(edgeNs, now);
        // What else is waiting was stamped before the clock moved.
        if (stepped_ && !steppedBefore) {
            while (input_.nextEdge(edgeNs)) {
            }
        }
    }

    updateAge(now);
    if (status_.locked && now - lastInWindowAt_ > kHoldover) {
        unlock(now - lastEdgeAt_ > kHoldover ? "no reference edge" : "no edge in the lock window");
    }
    // A slew is meant to last until the next edge. Without one it has to end.
    if (lastEdge_ && now - lastEdgeAt_ > kHoldover) {
        lastEdge_.reset();
        candidate_.reset();
        inWindow_ = 0;
        holdFrequency();
    }
}

void ReferenceLoop::updateAge(TimePoint now) {
    if (!status_.haveEdge) return;
    status_.secondsSinceEdge = std::chrono::duration<double>(now - lastEdgeAt_).count();
}

void ReferenceLoop::discard(TimePoint now) {
    uint64_t edgeNs = 0;
    while (input_.nextEdge(edgeNs)) {
    }
    updateAge(now);
}

void ReferenceLoop::restart(TimePoint now, bool armIfSilent) {
    if (status_.locked) unlock("the clock was stopped");
    lastEdge_.reset();
    candidate_.reset();
    inWindow_ = 0;
    extraEdges_ = 0;
    rejectedInARow_ = 0;
    frequencyReset_ = false;
    stepsLeft_ = kStepsToFindPhase;
    stepped_ = false;
    armAt_.reset();
    if (armIfSilent) armAt_ = now + kArmAfter;
    holdFrequency();
}

bool ReferenceLoop::isWholeSeconds(uint64_t fromNs, uint64_t toNs, int64_t& wholeSeconds,
                                   int64_t& errorNs) const {
    const int64_t elapsed = static_cast<int64_t>(toNs - fromNs);
    wholeSeconds = (elapsed + kNanosecondsPerSecond / 2) / kNanosecondsPerSecond;
    if (elapsed <= 0 || wholeSeconds < 1) return false;
    // What the clock was told to gain to move its phase is not an error.
    errorNs = elapsed - wholeSeconds * kNanosecondsPerSecond -
              std::llround(phasePull_ * static_cast<double>(wholeSeconds));
    const int64_t bound = status_.locked ? kCredibleLockedNsps : kCredibleNsps;
    return std::llabs(errorNs) <= bound * wholeSeconds;
}

void ReferenceLoop::onEdge(uint64_t edgeNs, TimePoint now) {
    ++status_.edges;
    if (!lastEdge_) {
        firstEdge(edgeNs, now);
        return;
    }
    if (edgeNs >= *lastEdge_ && edgeNs - *lastEdge_ < static_cast<uint64_t>(kBounceNs)) {
        ++status_.rejected;
        return;
    }
    int64_t wholeSeconds = 0;
    int64_t errorNs = 0;
    if (isWholeSeconds(*lastEdge_, edgeNs, wholeSeconds, errorNs)) {
        accept(edgeNs, wholeSeconds, errorNs, now);
    } else {
        reject(edgeNs, now);
    }
}

void ReferenceLoop::firstEdge(uint64_t edgeNs, TimePoint now) {
    lastEdge_ = edgeNs;
    lastEdgeAt_ = now;
    status_.haveEdge = true;
    status_.offsetNs = offsetFromSecondBoundary(edgeNs);
    countInWindow(status_.offsetNs, now);
    if (stepped_) {
        stepped_ = false;
        const int64_t shortfall = stepShortfallNs_ - status_.offsetNs;
        if (std::llabs(shortfall) <= kLargestShortfallNs) stepShortfallNs_ = shortfall;
    }
}

void ReferenceLoop::reject(uint64_t edgeNs, TimePoint now) {
    ++status_.rejected;
    ++rejectedInARow_;
    extraEdges_ += 2;
    if (!status_.locked) inWindow_ = 0;

    // One edge out of place is a glitch. A second one a whole number of
    // seconds after it is the pulse in a new place, or the clock in one:
    // somebody moved it. A good edge in between would have cleared this.
    int64_t wholeSeconds = 0;
    int64_t errorNs = 0;
    if (candidate_ && isWholeSeconds(*candidate_, edgeNs, wholeSeconds, errorNs)) {
        std::fprintf(stderr, "[ptpd] the reference is %lld ns from where it was: following it\n",
                     static_cast<long long>(offsetFromSecondBoundary(edgeNs) -
                                            offsetFromSecondBoundary(*lastEdge_)));
        stepsLeft_ = kStepsToFindPhase;
        accept(edgeNs, wholeSeconds, errorNs, now);
        return;
    }
    candidate_ = edgeNs;

    if (status_.locked) {
        if (extraEdges_ >= kTooManyExtraEdges) unlock("more than one edge a second");
        return;
    }
    if (rejectedInARow_ >= kRejectedToDoubtFrequency && !frequencyReset_) {
        // Whoever ran this clock before may have left it far from its own
        // frequency, where no two edges look a second apart. Once.
        frequencyReset_ = true;
        std::fprintf(stderr, "[ptpd] the reference edges are not one second apart\n");
        servo_ = {};
        integral_ = 0;
        phasePull_ = 0;
        input_.setFrequency(0);
        status_.driftNsps = 0;
        lastEdge_.reset();
        candidate_.reset();
    }
}

void ReferenceLoop::accept(uint64_t edgeNs, int64_t wholeSeconds, int64_t errorNs, TimePoint now) {
    lastEdge_ = edgeNs;
    lastEdgeAt_ = now;
    candidate_.reset();
    rejectedInARow_ = 0;
    extraEdges_ = std::max(0, extraEdges_ - 1);

    const int64_t offsetNs = offsetFromSecondBoundary(edgeNs);
    status_.offsetNs = offsetNs;

    // The servo is told how far the clock is from the frequency it holds, so
    // its own corrections come out of the measurement first. Left in, a phase
    // correction above 1 ppm would be read as drift and taken back.
    const int64_t reference = wholeSeconds * kNanosecondsPerSecond;
    const int64_t local =
        std::abs(phasePull_) > kLargestSmallChangeNsps
            ? reference
            : reference + errorNs - std::llround(integral_ * static_cast<double>(wholeSeconds));
    const double driftBefore = servo_.driftNsps + integral_;
    const t41ptp::ServoOutcome outcome =
        t41ptp::servoUpdate(servo_, tuning_, reference, local, offsetNs);

    if (outcome.stepClock) {
        if (stepsLeft_ > 0 || std::llabs(offsetNs) > kLargestSlewNs) {
            step(offsetNs);
        } else {
            slew(offsetNs);
        }
    } else if (outcome.adjustFrequency) {
        // ptp-servo.h leaves the sum of its terms unclamped: the caller that
        // touches the hardware is the one that bounds it.
        integral_ = outcome.integralTermNsps;
        const double total = std::clamp(outcome.freqAdjustNsps, -tuning_.maxFreqAdjustNsps,
                                        tuning_.maxFreqAdjustNsps);
        phasePull_ = total - servo_.driftNsps - integral_;
        input_.setFrequency(total);
        if (outcome.mode == t41ptp::ServoMode::Frequency &&
            std::abs(total - driftBefore) > kLargestSmallChangeNsps) {
            lastEdge_.reset();
        }
    }
    status_.driftNsps = servo_.driftNsps + integral_;
    countInWindow(offsetNs, now);
}

void ReferenceLoop::countInWindow(int64_t offsetNs, TimePoint now) {
    if (std::llabs(offsetNs) > tuning_.lockThresholdNs) {
        inWindow_ = 0;
        return;
    }
    lastInWindowAt_ = now;
    ++inWindow_;
    if (!status_.locked && inWindow_ >= kEdgesToLock) {
        status_.locked = true;
        extraEdges_ = 0;
        setGains(kProportionalLocked, kIntegralLocked);
    }
}

void ReferenceLoop::setGains(double proportional, double integral) {
    // The integral term is the accumulator times its gain, and it is the
    // clock's frequency: it has to come out the same.
    servo_.offsetAccumulator *= tuning_.ki / integral;
    tuning_.kp = proportional;
    tuning_.ki = integral;
}

/// Moves the clock onto the second. On the CM5's PHY a step is a read and a
/// write over a slow bus, and the clock ends up milliseconds behind where it
/// was sent. That is about the same every time, so what the first step was
/// short by is added to the next.
void ReferenceLoop::step(int64_t offsetNs) {
    if (stepsLeft_ > 0) --stepsLeft_;
    integral_ = 0;
    holdFrequency();
    input_.stepClock(stepShortfallNs_ - offsetNs);
    stepped_ = true;
    lastEdge_.reset();
}

/// Moves the clock by running it faster or slower until the next edge.
void ReferenceLoop::slew(int64_t offsetNs) {
    integral_ = 0;
    const double total = std::clamp(servo_.driftNsps - static_cast<double>(offsetNs),
                                    -tuning_.maxFreqAdjustNsps, tuning_.maxFreqAdjustNsps);
    phasePull_ = total - servo_.driftNsps;
    input_.setFrequency(total);
}

void ReferenceLoop::holdFrequency() {
    if (phasePull_ == 0) return;
    phasePull_ = 0;
    input_.setFrequency(servo_.driftNsps + integral_);
}

void ReferenceLoop::unlock(const char* why) {
    status_.locked = false;
    setGains(kProportional, kIntegral);
    inWindow_ = 0;
    stepsLeft_ = kStepsToFindPhase;
    std::fprintf(stderr, "[ptpd] %s: holding the last frequency, no longer announcing a lock\n",
                 why);
}

}  // namespace AES67::LinuxPtpd
