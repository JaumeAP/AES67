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
#include <utility>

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

    RateLoop loop(kRate, kLeft + 3 * kPeriod, RateLoop::stepFor(kPacket, 48000, kPeriod, 48000));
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
        // 5 ppm is a hundredth of a cent. Two clocks exactly alike are the
        // worst for it: the packet and the period then keep their places.
        CHECK(six.mostPpmOff < 5.0);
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

namespace {

struct Step {
    double furthest{0.0};  ///< the level from its target, in frames
    double mostPast{0.0};  ///< of the correction beyond the new drift, in ppm
    double steepest{0.0};  ///< the pitch, in ppm a second
};

/// A loop at rest whose clocks step by `ppm`, measured as the streams measure
/// it: whole packets come and whole frames are read, once a period.
Step stepBy(double ppm, size_t packet, size_t period) {
    constexpr double kTarget = 1000.0;
    const double seconds = static_cast<double>(period) / 48000.0;
    RateLoop loop(48000.0, kTarget, RateLoop::stepFor(packet, 48000, period, 48000));
    double sent = static_cast<double>(packet) / 3.0;
    double wanted = 0.0;
    double correction = 0.0;
    Step result;
    for (double now = 0.0; now < 800.0; now += seconds) {
        const bool stepped = now >= 400.0;
        const double drift = stepped ? ppm : 0.0;
        sent += static_cast<double>(period) * (1.0 + drift * 1e-6);
        wanted += static_cast<double>(period) * (1.0 + correction);
        const double read = std::floor(wanted);
        const double arrived = std::floor(sent / static_cast<double>(packet)) *
                               static_cast<double>(packet);
        const double level = kTarget + arrived + static_cast<double>(packet) / 2.0 - read;
        const double next = loop.update(level, seconds);
        if (stepped) {
            result.furthest = std::max(result.furthest, std::abs(sent - read));
            result.mostPast = std::max(result.mostPast, next * 1e6 - ppm);
            result.steepest =
                std::max(result.steepest, std::abs(next - correction) / seconds * 1e6);
        }
        correction = next;
    }
    return result;
}

}  // namespace

TEST_CASE("A clock that steps 200 ppm leaves a short ring its spare, and no corner in the pitch") {
    for (const size_t packet : {size_t{6}, size_t{48}}) {
        const Step step = stepBy(200.0, packet, 64);
        MESSAGE("packets of " << packet << ": level " << step.furthest << " frames off, steepest "
                              << step.steepest << " ppm/s");
        // The shortest ring has 4 ms to spare, 192 frames, and a thread that is
        // 2 ms late takes 96 of them.
        CHECK(step.furthest < 96.0);
        // It is wholly quick some 50 frames off, and 2 * 0.1 rad/s of those are
        // 200 ppm: at once, in a period of 1.3 ms, 150000 ppm a second. 150 are
        // a quarter of a cent.
        CHECK(step.steepest < 150.0);
    }
}

TEST_CASE("furthest() is as far as the level goes, whatever packet and period have in common") {
    for (const size_t packet : {size_t{6}, size_t{12}, size_t{48}, size_t{192}}) {
        for (const size_t period : {64, 191, 192, 256, 1024}) {
            const double common = RateLoop::stepFor(packet, 48000, period, 48000);
            const double gone = stepBy(200.0, packet, period).furthest;
            MESSAGE("packets of " << packet << ", periods of " << period << ": " << gone);
            CHECK(gone < RateLoop::furthest(48000.0, common));
        }
    }
    // Nor much less where it goes furthest: what is said too much is latency.
    for (const auto& [packet, period] : {std::pair{48, 64}, std::pair{192, 192}}) {
        const double common = RateLoop::stepFor(packet, 48000, period, 48000);
        CHECK(stepBy(200.0, packet, period).furthest > 0.85 * RateLoop::furthest(48000.0, common));
    }
}

TEST_CASE("A clock that steps 20 ppm, as one that warms up, is followed calmly") {
    // With the shortest packets, whose level is known best: a loop that turned
    // quick altogether would go 57 ppm past the drift. What it does go past it
    // brings the level back.
    const Step step = stepBy(20.0, 6, 64);
    MESSAGE("level " << step.furthest << " frames off, " << step.mostPast << " ppm past the drift");
    CHECK(step.mostPast < 25.0);
    CHECK(step.furthest < 48.0);
}

TEST_CASE("The level's step is what packet and period have in common") {
    CHECK(RateLoop::stepFor(48, 48000, 256, 48000) == 16.0);
    CHECK(RateLoop::stepFor(192, 48000, 256, 48000) == 64.0);
    CHECK(RateLoop::stepFor(6, 48000, 64, 48000) == 2.0);
    CHECK(RateLoop::stepFor(48, 48000, 240, 48000) == 48.0);
    CHECK(RateLoop::stepFor(96, 96000, 240, 48000) == 96.0);
    // 256 frames of 44.1 kHz are 278.6 of 48: next to nothing in common.
    CHECK(RateLoop::stepFor(48, 48000, 256, 44100) < 2.0);
    // 191 frames are nearly a packet of 192: 192 periods, 0.76 seconds, from one
    // end of it to the other, and a mean over one second leaves that much.
    CHECK(RateLoop::stepFor(192, 48000, 191, 48000) == doctest::Approx(83.2).epsilon(0.01));
    // 176.4 of the stream's frames, and packets of 176. It takes 1.76 seconds.
    CHECK(RateLoop::stepFor(176, 44100, 192, 48000) == doctest::Approx(112.2).epsilon(0.01));
}

TEST_CASE("A packet that slips past the period is not a clock that stepped") {
    // Periods of 240 and packets of 48: the level is the same for minutes, and
    // then a whole packet another.
    const auto mostAfterSlip = [](double step) {
        RateLoop loop(48000.0, 1000.0, step);
        double most = 0.0;
        for (int i = 0; i < 400 * 200; ++i) loop.update(1000.0, 0.005);
        for (int i = 0; i < 10 * 200; ++i) most = std::max(most, loop.update(1048.0, 0.005));
        return most * 1e6;
    };
    // 2 * 0.006 rad/s of 48 frames are 12 ppm.
    CHECK(mostAfterSlip(RateLoop::stepFor(48, 48000, 240, 48000)) < 13.0);
    CHECK(mostAfterSlip(1.0) > 50.0);
}

TEST_CASE("Starting again keeps the drift that was found") {
    RateLoop loop(48000.0, 1000.0, 48.0);
    for (int i = 0; i < 20000; ++i) loop.update(1010.0, 0.005);
    const double before = loop.driftPpm();
    CHECK(before > 0.0);
    loop.restart();
    CHECK(loop.driftPpm() == before);
}
