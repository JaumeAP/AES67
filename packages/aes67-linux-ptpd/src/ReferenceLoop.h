//
// ReferenceLoop.h
// AES67 Linux PTP daemon
// What one pulse per second does to the clock that stamps it.
//
// Platform-free: the pulse input is an interface, so that lost, doubled, late
// and misplaced edges can be tried without a board. ExternalReference.h is the
// Linux half, which reads the edges from a PTP hardware clock and moves it.
//
// The servo is packages/t41-ptp's ptp-servo, the one the Teensy box runs
// against its word clock. What is here is what comes before it: which edges
// to believe, and how to bring the clock near enough for a servo to hold it.
//
#pragma once

#include "ptp/ptp-servo.h"

#include <chrono>
#include <cstdint>
#include <optional>

namespace AES67::LinuxPtpd {

/// A clock that stamps the edges of an input, and that can be moved.
class PulseInput {
public:
    virtual ~PulseInput() = default;

    /// The next edge waiting to be read, in the time of the clock itself.
    virtual bool nextEdge(uint64_t& edgeNs) = 0;

    /// Moves the clock by `ns` at once. It may land short of it, and may lose
    /// its frequency: see ReferenceLoop::step(). False if it has not moved.
    virtual bool stepClock(int64_t ns) = 0;

    /// Runs the clock this much faster than its oscillator, in ns per second.
    /// False if it goes on as it was.
    virtual bool setFrequency(double nsPerSecond) = 0;

    /// Asks the clock for edges, again if it was asked before.
    virtual void arm() = 0;
};

/// Where the clock's time is coming from, which is the first thing anyone
/// looking at this daemon wants to know.
enum class ClockSourceState {
    /// No reference at all: the NIC's crystal, free-running. Precise, and
    /// drifting away from everything that is not on this network.
    Internal,
    /// A reference is configured but the clock is not following it: no edge
    /// has arrived yet, the servo has not settled, or the edges stopped.
    Waiting,
    /// Locked to the pulse arriving on the PHC's input.
    External,
};

const char* nameOf(ClockSourceState state);

struct ReferenceStatus {
    bool available = false;   ///< a reference is configured
    bool locked = false;      ///< inside the lock window for long enough
    int64_t offsetNs = 0;     ///< the last edge's distance from the second
    double driftNsps = 0;     ///< the frequency the clock is held at
    uint64_t edges = 0;       ///< edges seen since start
    uint64_t rejected = 0;    ///< edges dropped as not credible
    bool haveEdge = false;    ///< an edge has been believed since start
    /// Seconds since the last credible edge, so a line reporting a lock also
    /// says how old the evidence for it is.
    double secondsSinceEdge = 0;

    ClockSourceState state() const {
        if (!available) return ClockSourceState::Internal;
        return locked ? ClockSourceState::External : ClockSourceState::Waiting;
    }
};

class ReferenceLoop {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    /// How long without an edge inside the window before a locked clock stops
    /// calling itself locked: three lost edges, plus the quarter of a second
    /// that a driver without an interrupt (the CM5's PHY) may take to report
    /// the next one, and a margin. Until then the clock holds its frequency.
    static constexpr std::chrono::milliseconds kHoldover{3500};

    /// Edges in a row inside the window before saying locked.
    static constexpr int kEdgesToLock = 10;

    /// How long to wait for an edge before asking the clock for them again.
    static constexpr std::chrono::seconds kArmAfter{3};

    /// `startFrequency` is what the clock is already running at: it keeps the
    /// correction of the program that ran before.
    ReferenceLoop(PulseInput& input, int64_t lockWindowNs, double startFrequency = 0);

    /// Reads whatever edges are waiting and steers the clock. Cheap when
    /// nothing has arrived, which is almost every call. The clock is only
    /// touched right after an edge, never while one is due: the CM5 loses an
    /// edge that arrives, or is waiting to be read, while its clock is busy.
    void service(TimePoint now);

    /// Lets go of a lock that no edge has confirmed for too long. Part of
    /// service(), and all that may be done while the clock must not be touched.
    void checkAge(TimePoint now);

    /// Starts looking for the pulse from nothing, keeping the frequency. For
    /// a clock that has been stopped, as the CM5's is without a carrier. With
    /// `armIfSilent` the input is asked for edges again if none comes by
    /// itself, and only then: turning it off or on twice can hang that driver.
    void restart(TimePoint now, bool armIfSilent);

    /// Reads the edges that are waiting and believes none of them, for while
    /// the clock is stopped. What it stamps then is one old time after another.
    void discard(TimePoint now);

    /// A lock there is stays, and is held to the new window from now on.
    void setLockWindow(int64_t ns) { tuning_.lockThresholdNs = ns; }

    const ReferenceStatus& status() const { return status_; }

private:
    void onEdge(uint64_t edgeNs, TimePoint now);
    void firstEdge(uint64_t edgeNs, TimePoint now);
    void reject(uint64_t edgeNs, TimePoint now);
    void accept(uint64_t edgeNs, int64_t wholeSeconds, int64_t errorNs, TimePoint now);
    void countInWindow(int64_t offsetNs, TimePoint now);
    void retune();
    void allowForGaps(int64_t wholeSeconds);
    void learn(double nsps);
    void comeNearer(int64_t offsetNs, int64_t wholeSeconds);
    void step(int64_t offsetNs);
    void slew(int64_t offsetNs);
    void measureAgain();
    void command(double nsps);
    void updateAge(TimePoint now);
    void unlock(const char* why);
    bool isWholeSeconds(uint64_t fromNs, uint64_t toNs, int64_t& wholeSeconds,
                        int64_t& errorNs) const;

    PulseInput& input_;
    t41ptp::ServoState servo_{};
    t41ptp::ServoTuning tuning_{};

    /// What the clock needs to keep pace with the pulse, as far as is known.
    double frequency() const;
    /// The rest of what it was told to run at: it is there to move the phase,
    /// and has to be taken out of what is measured.
    double phasePull() const { return commandedNsps_ - frequency(); }

    double commandedNsps_ = 0;  ///< what the clock was last told to run at

    struct Slew {
        int64_t fromNs;       ///< the offset there was
        int64_t nsPerSecond;  ///< and how much of it was to go in each second
    };

    /// What is known of the pulse, all of it forgotten by restart().
    struct Search {
        std::optional<uint64_t> lastEdge;   ///< the last edge believed
        std::optional<uint64_t> candidate;  ///< out of place, or the first of a new place
        std::optional<TimePoint> armAt;
        std::optional<Slew> slew;           ///< the one the clock is in
        /// Seconds between two edges, the most there have been of late: more
        /// than one when some are missing. A correction may last as long.
        int64_t longestGap = 1;
        int edgesSinceLongestGap = 0;
        int inWindow = 0;
        int extraEdges = 0;  ///< +2 for one out of place, -1 for a good one
        int rejectedInARow = 0;
        bool stepped = false;  ///< the last step's result is still to be seen
    };
    Search search_{};

    TimePoint lastEdgeAt_{};
    TimePoint lastInWindowAt_{};
    int64_t stepShortfallNs_ = 0;
    double lockedNsps_ = 0;  ///< the frequency at the last edge of a lock

    ReferenceStatus status_{};
};

}  // namespace AES67::LinuxPtpd
