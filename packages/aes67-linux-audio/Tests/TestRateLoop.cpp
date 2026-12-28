//
// TestRateLoop.cpp
// AES67 Linux audio
//
// Hours of two clocks that differ, by arithmetic alone: packets come at the
// sender's, periods go at the card's, and RingGuard, the one the shared
// receiver runs, stands at the ring's ends. It must never have to do anything.
// With the loop taken out it has to, or the simulation would show nothing.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/RingGuard.h"
#include "RateLoop.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

using AES67::LinuxAudio::RateLoop;
using AES67::RTP::RingGuard;

namespace {

struct Hours {
    int interruptions{0};
    double foundPpm{0.0};
    double mostPpmOff{0.0};  ///< of the correction, once settled
    size_t least{1000000};
    size_t most{0};
};

/// 48 kHz packets of 48 frames into a card with periods of 256 and a buffer of
/// three. `ppm` is how much faster the sender's clock is.
Hours simulate(double ppm, double hours, bool withLoop) {
    constexpr double kRate = 48000.0;
    constexpr size_t kPacket = 48;
    constexpr size_t kPeriod = 256;
    constexpr size_t kLeft = 48 + 192;
    const double packetSeconds = kPacket / (kRate * (1.0 + ppm * 1e-6));
    const double periodSeconds = kPeriod / kRate;

    RateLoop loop(kRate, kLeft + 3 * kPeriod, kPacket);
    RingGuard guard(16384);
    Hours result;
    size_t ring = 0;
    double fraction = 0.0;
    double nextPacket = 0.0;
    bool running = false;
    const auto periods = static_cast<int64_t>(hours * 3600.0 / periodSeconds);
    for (int64_t period = 0; period < periods; ++period) {
        const double now = static_cast<double>(period) * periodSeconds;
        for (; nextPacket <= now; nextPacket += packetSeconds) {
            const RingGuard::Step step = guard.next(ring, kPacket);
            if (step.drop || step.silence > 0) ++result.interruptions;
            ring += step.silence + (step.drop ? 0 : kPacket);
        }
        running = running || ring >= kLeft + kPeriod;
        if (!running) continue;
        const double correction =
            withLoop ? loop.update(static_cast<double>(ring + 2 * kPeriod), periodSeconds) : 0.0;
        fraction += kPeriod * (1.0 + correction);
        const auto wanted = static_cast<size_t>(fraction);
        fraction -= static_cast<double>(wanted);
        if (wanted > ring) ++result.interruptions;
        ring -= std::min(wanted, ring);
        if (now > 600.0) {
            result.least = std::min(result.least, ring);
            result.most = std::max(result.most, ring);
            result.mostPpmOff = std::max(result.mostPpmOff, std::abs(correction * 1e6 - ppm));
        }
    }
    result.foundPpm = loop.driftPpm();
    return result;
}

}  // namespace

TEST_CASE("Six hours at 100 ppm, either way, and RingGuard has nothing to do") {
    for (const double ppm : {100.0, -100.0, 0.0, 200.0, -200.0}) {
        const Hours six = simulate(ppm, 6.0, true);
        MESSAGE(ppm << " ppm: found " << six.foundPpm << ", correction within " << six.mostPpmOff
                    << " ppm, ring " << six.least << " to " << six.most);
        CHECK(six.interruptions == 0);
        CHECK(std::abs(six.foundPpm - ppm) < 2.0);
        // 10 ppm is a sixtieth of a cent. Two clocks exactly alike are the
        // worst for it: the packet and the period then keep their places.
        CHECK(six.mostPpmOff < 10.0);
        // One packet and 4 ms, and never more than a packet from it.
        CHECK(six.least >= 240 - 48);
        CHECK(six.most <= 240 + 48);
    }
}

TEST_CASE("Without the loop the same hours do interrupt") {
    CHECK(simulate(100.0, 1.0, false).interruptions > 0);
    CHECK(simulate(-100.0, 1.0, false).interruptions > 0);
}

TEST_CASE("The correction has a limit and the integral does not run past it") {
    RateLoop loop(48000.0, 1000.0, 48.0);
    for (int i = 0; i < 100000; ++i) {
        CHECK(loop.update(40000.0, 0.005) <= RateLoop::kMostCorrection);
    }
    CHECK(loop.driftPpm() <= 1000.0);
    // And it is let go of as soon as the level is on the other side.
    double correction = 1.0;
    for (int i = 0; i < 2000; ++i) correction = loop.update(0.0, 0.005);
    CHECK(correction < 0.0);
}

TEST_CASE("A clock that steps 100 ppm is followed without a corner in the pitch") {
    constexpr double kSeconds = 256.0 / 48000.0;
    RateLoop loop(48000.0, 1000.0, 48.0);
    double level = 1000.0;
    double correction = 0.0;
    double steepest = 0.0;
    double lowest = level;
    double highest = level;
    for (int i = 0; i < 600 * 48000 / 256; ++i) {
        const double ppm = i < 300 * 48000 / 256 ? 0.0 : 100.0;
        level += 256.0 * (ppm * 1e-6 - correction);
        const double next = loop.update(level, kSeconds);
        steepest = std::max(steepest, std::abs(next - correction) / kSeconds * 1e6);
        correction = next;
        lowest = std::min(lowest, level);
        highest = std::max(highest, level);
    }
    CHECK(std::abs(loop.driftPpm() - 100.0) < 1.0);
    // The level goes no further than drift / (e * 0.012 rad/s), which is what a
    // critically damped loop of that frequency lets it. It is less, because 48
    // frames off it turns quick.
    CHECK(highest - 1000.0 < 48000.0 * 100e-6 / (std::exp(1.0) * 0.012));
    CHECK(lowest > 1000.0 - 24.0);
    // A loop that turned quick at once would move by its 160 ppm for 1 ms in a
    // period, 30000 ppm a second.
    CHECK(steepest < 60.0);
    MESSAGE("steepest " << steepest << " ppm/s, level " << lowest << " to " << highest);
}

TEST_CASE("Starting again keeps the drift that was found") {
    RateLoop loop(48000.0, 1000.0, 48.0);
    for (int i = 0; i < 20000; ++i) loop.update(1010.0, 0.005);
    const double before = loop.driftPpm();
    CHECK(before > 0.0);
    loop.restart();
    CHECK(loop.driftPpm() == before);
}
