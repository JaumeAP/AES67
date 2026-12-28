//
// SimulatedPhc.h
// aes67-linux-ptpd - Tests
//
// A clock with a pulse on its input, as the PHY of a Compute Module 5 keeps
// one: what ReferenceLoop has to live with, without the board.
//
// The behaviour is that of the driver (drivers/net/phy/bcm-phy-ptp.c of
// raspberrypi/linux) and of the register notes of github.com/jclark/
// bcm54210pe-ptp-re, all of it adjustable so that a clock without those
// limits can be simulated too:
//   - it holds one edge, the last one, until the driver looks for it, which
//     is every quarter of a second;
//   - to read, step or steer it takes milliseconds, and an edge that arrives
//     meanwhile is lost; a read or a step also loses the one being held;
//   - a step is a read and a write, and lands milliseconds behind;
//   - a step puts the clock back at the frequency of its crystal;
//   - without a carrier it stands still, and gives the same edge every time.
//
#pragma once

#include "ReferenceLoop.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <deque>
#include <random>

namespace AES67::LinuxPtpd::Tests {

class SimulatedPhc : public PulseInput {
public:
    // The clock.
    double crystalNsps = 18000;        ///< how fast the oscillator runs, uncorrected
    int64_t resolutionNs = 8;
    int64_t pollNs = 250000000;        ///< 0: an edge can be read at once
    int64_t busyReadNs = 2300000;
    int64_t busySteerNs = 1500000;
    int64_t stepShortfallNs = 4700000;
    int64_t stepScatterNs = 200000;
    bool stepLosesFrequency = true;
    bool stepsWork = true;             ///< false: it refuses, and does not move
    bool frequencyWorks = true;        ///< false: it refuses, and goes on as it was
    bool carrier = true;
    bool armed = true;

    // The pulse.
    bool pulse = true;
    double periodNs = 1e9;
    double jitterNs = 10;       ///< standard deviation
    double lossProbability = 0;
    int missing = 0;            ///< so many in a row are not there...
    int ofEvery = 0;            ///< ...of every so many; 0: they all are
    int pulses = 0;             ///< so far, there or not: where in the pattern it is
    double doubleProbability = 0;
    int64_t doubleAfterNs = 300000000;
    int64_t displaceNextNs = 0;  ///< the next edge only, by this much

    // What was done to it.
    int steps = 0;
    int steerings = 0;
    int arms = 0;
    int lostToBusy = 0;
    double frequencyNsps = 0;

    explicit SimulatedPhc(uint64_t startNs, unsigned seed = 1) : start_(startNs), random_(seed) {}

    /// Lets time pass. Small steps: the pulse is placed inside them exactly.
    void advance(int64_t ns) {
        const int64_t until = now_ + ns;
        while (now_ < until) {
            const int64_t nextEdge = extraEdgeAt_ >= 0 ? std::min(extraEdgeAt_, edgeAt_) : edgeAt_;
            int64_t to = std::min(until, std::max(nextEdge, now_ + 1));
            if (pollNs > 0) to = std::min(to, std::max(pollAt_, now_ + 1));
            run(to);
            if (now_ >= edgeAt_) mainEdge();
            if (extraEdgeAt_ >= 0 && now_ >= extraEdgeAt_) {
                extraEdgeAt_ = -1;
                capture();
            }
            if (pollNs > 0 && now_ >= pollAt_) {
                pollAt_ += pollNs;
                deliver();
            }
        }
    }

    /// The time a reading of the clock would give.
    uint64_t localNow() const {
        return start_ + static_cast<uint64_t>(std::llround(phase_));
    }

    /// How far the clock really is from the pulse, whatever has been read.
    double truePhaseError() const {
        const double sinceEdge = static_cast<double>(now_) - lastIdealEdge_;
        const double local = std::fmod(static_cast<double>(start_ % 1000000000ULL) + phase_ -
                                           sinceEdge * rate() + 1e12,
                                       1e9);
        return local > 5e8 ? local - 1e9 : local;
    }

    ReferenceLoop::TimePoint steadyNow() const {
        return ReferenceLoop::TimePoint{} + std::chrono::hours(1) + std::chrono::nanoseconds(now_);
    }

    /// Somebody else moves the clock.
    void shift(int64_t ns) { phase_ += static_cast<double>(ns); }

    // PulseInput.
    bool nextEdge(uint64_t& edgeNs) override {
        if (waiting_.empty()) return false;
        edgeNs = waiting_.front();
        waiting_.pop_front();
        return true;
    }

    bool stepClock(int64_t ns) override {
        if (!stepsWork) return false;
        ++steps;
        if (stepLosesFrequency) frequencyNsps = 0;
        held_ = false;
        busyUntil_ = now_ + busyReadNs + busySteerNs;
        std::uniform_real_distribution<double> scatter(-1, 1);
        phase_ += static_cast<double>(ns - stepShortfallNs) +
                  scatter(random_) * static_cast<double>(stepScatterNs);
        return true;
    }

    bool setFrequency(double nsPerSecond) override {
        if (!frequencyWorks) return false;
        ++steerings;
        busyUntil_ = std::max(busyUntil_, now_ + busySteerNs);
        frequencyNsps = nsPerSecond;
        return true;
    }

    void arm() override {
        ++arms;
        armed = true;
    }

private:
    double rate() const { return carrier ? 1.0 + (crystalNsps + frequencyNsps) * 1e-9 : 0.0; }

    void run(int64_t to) {
        phase_ += static_cast<double>(to - now_) * rate();
        now_ = to;
    }

    void mainEdge() {
        lastIdealEdge_ = static_cast<double>(now_) - edgeJitter_;
        ideal_ += periodNs;
        // Not made with a deviation of zero, which the standard does not allow.
        edgeJitter_ = jitterNs > 0 ? std::normal_distribution<double>(0, jitterNs)(random_) : 0;
        edgeJitter_ += static_cast<double>(displaceNextNs);
        displaceNextNs = 0;
        edgeAt_ = static_cast<int64_t>(ideal_ + edgeJitter_);
        std::uniform_real_distribution<double> chance(0, 1);
        const int count = pulses++;
        if (!pulse || (ofEvery > 0 && count % ofEvery < missing)) return;
        if (chance(random_) < doubleProbability) extraEdgeAt_ = now_ + doubleAfterNs;
        if (chance(random_) < lossProbability) return;
        capture();
    }

    void capture() {
        if (!armed || !pulse) return;
        if (now_ < busyUntil_) {
            ++lostToBusy;
            return;
        }
        held_ = true;
        heldNs_ = localNow() / static_cast<uint64_t>(resolutionNs) *
                  static_cast<uint64_t>(resolutionNs);
        if (pollNs == 0) deliver();
    }

    void deliver() {
        if (!held_) return;
        held_ = false;
        waiting_.push_back(heldNs_);
    }

    int64_t now_ = 0;
    // From start_: a double cannot hold today in nanoseconds.
    uint64_t start_;
    double phase_ = 0;
    double ideal_ = 1.37e9;
    double edgeJitter_ = 0;
    double lastIdealEdge_ = 0.37e9;
    int64_t edgeAt_ = 1370000000;
    int64_t extraEdgeAt_ = -1;
    int64_t pollAt_ = 90000000;
    int64_t busyUntil_ = 0;
    bool held_ = false;
    uint64_t heldNs_ = 0;
    std::deque<uint64_t> waiting_;
    std::mt19937 random_;
};

}  // namespace AES67::LinuxPtpd::Tests
