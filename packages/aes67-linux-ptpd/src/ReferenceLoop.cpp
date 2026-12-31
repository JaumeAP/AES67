#include "ReferenceLoop.h"

#include "ReferenceMath.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>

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

/// Beyond this the clock is stepped, and slewed up to it. A step of the CM5's
/// clock lands up to 4.7 ms from where it was sent, so it is no way to correct
/// less than that; and 2 ms are slewed in some twenty seconds.
constexpr int64_t kLargestSlewNs = 2000000;

/// A step that falls short by more than this was not measured right.
constexpr int64_t kLargestShortfallNs = 20000000;

/// Bad edges in a row, without a lock, that put the frequency this clock is
/// held at in doubt.
constexpr int kRejectedToDoubtFrequency = 10;

/// How many edges the longest gap between two of them is remembered for.
constexpr int kEdgesToForgetGap = 8;

/// The gains until it locks are the box's: a word clock through a divider is
/// the same kind of reference here as it is there. Once locked they are lower,
/// because here an edge can be lost: a correction meant for one second then
/// lasts two or three, and at the full gain it overshoots the lock window.
/// Before the lock allowForGaps() lowers them when edges are missing.
constexpr double kProportional = 1.0;
constexpr double kIntegral = 0.5;
constexpr double kProportionalLocked = 0.5;
constexpr double kIntegralLocked = 0.1;

/// A change of frequency reaches the clock up to a quarter of a second after
/// the edge that asked for it, so the second that follows is part one and part
/// the other. Above this, in ns per second, that second measures nothing.
constexpr double kLargestSmallChangeNsps = 500;

/// The part of a change of frequency that may be missing from that second.
constexpr double kLateShare = 0.3;

/// Search::extraEdges at which the input is no pulse per second.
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
    : input_(input) {
    retune();
    tuning_.maxDriftNsps = static_cast<double>(kCredibleNsps);
    tuning_.lockThresholdNs = lockWindowNs;
    servo_.driftNsps =
        std::clamp(startFrequency, -tuning_.maxFreqAdjustNsps, tuning_.maxFreqAdjustNsps);
    commandedNsps_ = servo_.driftNsps;
    status_.available = true;
    status_.driftNsps = servo_.driftNsps;
}

void ReferenceLoop::service(TimePoint now) {
    if (search_.armAt && now >= *search_.armAt) {
        search_.armAt.reset();
        std::fprintf(stderr, "[ptpd] no reference edge yet: asking the clock for them again\n");
        input_.arm();
    }

    uint64_t edgeNs = 0;
    while (input_.nextEdge(edgeNs)) {
        search_.armAt.reset();
        const bool steppedBefore = search_.stepped;
        onEdge(edgeNs, now);
        // What else is waiting was stamped before the clock moved.
        if (search_.stepped && !steppedBefore) {
            while (input_.nextEdge(edgeNs)) {
            }
        }
    }

    checkAge(now);
    // A slew is meant to last until the next edge. Without one it has to end.
    if (search_.lastEdge && now - lastEdgeAt_ > kHoldover) {
        search_.candidate.reset();
        search_.inWindow = 0;
        measureAgain();
    }
}

void ReferenceLoop::checkAge(TimePoint now) {
    updateAge(now);
    if (status_.locked && now - lastInWindowAt_ > kHoldover) {
        unlock(now - lastEdgeAt_ > kHoldover ? "no reference edge" : "no edge in the lock window");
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
    search_ = {};
    if (armIfSilent) search_.armAt = now + kArmAfter;
    // Even when it is the one already asked for: the clock may have forgotten.
    command(frequency());
}

double ReferenceLoop::frequency() const {
    return servo_.driftNsps + servo_.offsetAccumulator * tuning_.ki;
}

/// Every change of the clock's frequency. One that is refused is not one: what
/// the clock runs at is still the last that was not.
void ReferenceLoop::command(double nsps) {
    const double bounded = std::clamp(nsps, -tuning_.maxFreqAdjustNsps, tuning_.maxFreqAdjustNsps);
    if (input_.setFrequency(bounded)) commandedNsps_ = bounded;
}

bool ReferenceLoop::isWholeSeconds(uint64_t fromNs, uint64_t toNs, int64_t& wholeSeconds,
                                   int64_t& errorNs) const {
    const int64_t elapsed = static_cast<int64_t>(toNs - fromNs);
    wholeSeconds = (elapsed + kNanosecondsPerSecond / 2) / kNanosecondsPerSecond;
    if (elapsed <= 0 || wholeSeconds < 1) return false;
    // What the clock was told to gain to move its phase is not an error, nor
    // is the part of it that came late.
    errorNs = elapsed - wholeSeconds * kNanosecondsPerSecond -
              std::llround(phasePull() * static_cast<double>(wholeSeconds));
    const int64_t bound = (status_.locked ? kCredibleLockedNsps : kCredibleNsps) * wholeSeconds +
                          std::llround(std::abs(phasePull()) * kLateShare);
    return std::llabs(errorNs) <= bound;
}

void ReferenceLoop::onEdge(uint64_t edgeNs, TimePoint now) {
    ++status_.edges;
    if (!search_.lastEdge) {
        firstEdge(edgeNs, now);
        return;
    }
    if (edgeNs >= *search_.lastEdge &&
        edgeNs - *search_.lastEdge < static_cast<uint64_t>(kBounceNs)) {
        ++status_.rejected;
        return;
    }
    int64_t wholeSeconds = 0;
    int64_t errorNs = 0;
    if (isWholeSeconds(*search_.lastEdge, edgeNs, wholeSeconds, errorNs)) {
        accept(edgeNs, wholeSeconds, errorNs, now);
    } else {
        reject(edgeNs, now);
    }
}

void ReferenceLoop::firstEdge(uint64_t edgeNs, TimePoint now) {
    search_.lastEdge = edgeNs;
    lastEdgeAt_ = now;
    status_.haveEdge = true;
    status_.offsetNs = offsetFromSecondBoundary(edgeNs);
    countInWindow(status_.offsetNs, now);
    if (search_.stepped) {
        search_.stepped = false;
        const int64_t shortfall = stepShortfallNs_ - status_.offsetNs;
        if (std::llabs(shortfall) <= kLargestShortfallNs) stepShortfallNs_ = shortfall;
    }
}

void ReferenceLoop::reject(uint64_t edgeNs, TimePoint now) {
    ++status_.rejected;
    ++search_.rejectedInARow;
    search_.extraEdges += 2;
    if (!status_.locked) search_.inWindow = 0;

    // One edge out of place is a glitch. A second one a whole number of
    // seconds after it is the pulse in a new place, or the clock in one:
    // somebody moved it. A good edge in between would have cleared this.
    int64_t wholeSeconds = 0;
    int64_t errorNs = 0;
    if (search_.candidate && isWholeSeconds(*search_.candidate, edgeNs, wholeSeconds, errorNs)) {
        std::fprintf(stderr, "[ptpd] the reference is %lld ns from where it was: following it\n",
                     static_cast<long long>(offsetFromSecondBoundary(edgeNs) -
                                            offsetFromSecondBoundary(*search_.lastEdge)));
        accept(edgeNs, wholeSeconds, errorNs, now);
        return;
    }
    search_.candidate = edgeNs;

    if (status_.locked) {
        if (search_.extraEdges >= kTooManyExtraEdges) unlock("more than one edge a second");
        return;
    }
    if (search_.rejectedInARow >= kRejectedToDoubtFrequency) {
        // Whoever ran this clock before may have left it far from its own
        // frequency, where no two edges look a second apart; or it was learned
        // from edges that were out of place, and that can happen again.
        search_.rejectedInARow = 0;
        std::fprintf(stderr, "[ptpd] the reference edges are not one second apart\n");
        // What it locked at is tried first, and once.
        servo_ = {};
        learn(std::exchange(lockedNsps_, 0));
        search_.candidate.reset();
        measureAgain();
        status_.driftNsps = frequency();
    }
}

void ReferenceLoop::accept(uint64_t edgeNs, int64_t wholeSeconds, int64_t errorNs, TimePoint now) {
    search_.lastEdge = edgeNs;
    lastEdgeAt_ = now;
    search_.candidate.reset();
    search_.rejectedInARow = 0;
    search_.extraEdges = std::max(0, search_.extraEdges - 1);

    const int64_t offsetNs = offsetFromSecondBoundary(edgeNs);
    status_.offsetNs = offsetNs;
    allowForGaps(wholeSeconds);

    // The servo is told how far the clock is from the frequency it holds, so
    // its own corrections come out of the measurement first. Left in, a phase
    // correction above 1 ppm would be read as drift and taken back.
    const double before = frequency();
    const int64_t reference = wholeSeconds * kNanosecondsPerSecond;
    const bool measured = std::abs(phasePull()) <= kLargestSmallChangeNsps;
    const int64_t local =
        measured ? reference + errorNs -
                       std::llround((before - servo_.driftNsps) * static_cast<double>(wholeSeconds))
                 : reference;
    const t41ptp::ServoOutcome outcome =
        t41ptp::servoUpdate(servo_, tuning_, reference, local, offsetNs);

    if (outcome.stepClock) {
        // The servo does not learn a frequency less than 1 ppm away while the
        // offset is this large. It has to be learned here: the offset may be
        // that large because of it.
        const double error =
            measured ? static_cast<double>(errorNs) / static_cast<double>(wholeSeconds) : 0;
        learn(before - error);
        comeNearer(offsetNs, wholeSeconds);
    } else if (outcome.adjustFrequency) {
        search_.slew.reset();
        command(outcome.freqAdjustNsps);
        if (outcome.mode == t41ptp::ServoMode::Frequency &&
            std::abs(frequency() - before) > kLargestSmallChangeNsps) {
            search_.lastEdge.reset();
        }
    }
    status_.driftNsps = frequency();
    countInWindow(offsetNs, now);
    if (status_.locked && search_.inWindow > 0) lockedNsps_ = frequency();
}

void ReferenceLoop::countInWindow(int64_t offsetNs, TimePoint now) {
    if (std::llabs(offsetNs) > tuning_.lockThresholdNs) {
        search_.inWindow = 0;
        return;
    }
    lastInWindowAt_ = now;
    ++search_.inWindow;
    if (!status_.locked && search_.inWindow >= kEdgesToLock) {
        status_.locked = true;
        search_.extraEdges = 0;
        retune();
    }
}

/// The gains for where it stands: those of the lock, or, without one, those for
/// the longest gap between two edges there has been of late.
void ReferenceLoop::retune() {
    const auto seconds = static_cast<double>(search_.longestGap);
    const double proportional = status_.locked ? kProportionalLocked : kProportional / seconds;
    const double integral =
        status_.locked ? kIntegralLocked : kIntegral / (seconds * seconds);
    // The integral term is the accumulator times its gain, and it is the
    // clock's frequency: it has to come out the same.
    servo_.offsetAccumulator *= tuning_.ki / integral;
    tuning_.kp = proportional;
    tuning_.ki = integral;
}

/// A correction lasts until the next edge, and what is meant for one second
/// overshoots by as much again in two. With edges missing in a pattern every
/// correction can fall on the same gap and none get nearer, so before the lock
/// each is made for the longest gap there has been of late.
void ReferenceLoop::allowForGaps(int64_t wholeSeconds) {
    if (wholeSeconds >= search_.longestGap ||
        ++search_.edgesSinceLongestGap >= kEdgesToForgetGap) {
        search_.longestGap = wholeSeconds;
        search_.edgesSinceLongestGap = 0;
    }
    if (!status_.locked) retune();
}

/// What the clock needs to keep pace is this, and there is no integral on top.
void ReferenceLoop::learn(double nsps) {
    servo_.driftNsps = std::clamp(nsps, -tuning_.maxFreqAdjustNsps, tuning_.maxFreqAdjustNsps);
    servo_.offsetAccumulator = 0;
}

/// What an offset too large for the servo asks for, `wholeSeconds` after the
/// edge before.
void ReferenceLoop::comeNearer(int64_t offsetNs, int64_t wholeSeconds) {
    if (std::llabs(offsetNs) > kLargestSlewNs) {
        step(offsetNs);
        return;
    }
    if (search_.slew) {
        // A quarter of what a slew was to take away may be missing, or too
        // much. When it is more than half, that is the error of the frequency,
        // which the slew only balances and every other one would too: nothing
        // is measured while the clock is being pulled.
        const int64_t meant = search_.slew->nsPerSecond * wholeSeconds;
        const int64_t gone = search_.slew->fromNs - offsetNs;
        if (std::llabs(gone - meant) > std::llabs(meant) / 2) {
            measureAgain();
            return;
        }
    }
    slew(offsetNs);
}

/// Moves the clock onto the second. On the CM5's PHY a step is a read and a
/// write over a slow bus, and the clock ends up milliseconds behind where it
/// was sent. That is about the same every time, so what the first step was
/// short by is added to the next.
void ReferenceLoop::step(int64_t offsetNs) {
    // A refusal leaves everything as it was, and the next edge asks again.
    if (!input_.stepClock(stepShortfallNs_ - offsetNs)) return;
    search_.stepped = true;
    search_.slew.reset();
    search_.lastEdge.reset();
    // After it and not before: the CM5's driver writes the time into the
    // register that says whether the frequency is in force, and clears that.
    command(frequency());
}

/// Moves the clock by running it faster or slower until the next edge.
void ReferenceLoop::slew(int64_t offsetNs) {
    const int64_t nsPerSecond = offsetNs / search_.longestGap;
    command(frequency() - static_cast<double>(nsPerSecond));
    // At the end of its range the clock gets nearer more slowly than it was
    // asked to, and that says nothing about its frequency.
    search_.slew.reset();
    if (std::llround(phasePull()) == -nsPerSecond) search_.slew = Slew{offsetNs, nsPerSecond};
}

/// The next two edges are to be a second of this frequency and nothing else.
void ReferenceLoop::measureAgain() {
    search_.lastEdge.reset();
    search_.slew.reset();
    if (phasePull() != 0) command(frequency());
}

void ReferenceLoop::unlock(const char* why) {
    status_.locked = false;
    retune();
    search_.inWindow = 0;
    std::fprintf(stderr, "[ptpd] %s: holding the last frequency, no longer announcing a lock\n",
                 why);
}

}  // namespace AES67::LinuxPtpd
