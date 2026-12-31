//
// TestReferenceLoop.cpp
// AES67 Linux PTP daemon
//
// The clock against its pulse: found from anywhere, held through lost, late,
// doubled and misplaced edges, and not believed when it is no pulse per second.
// The clock is Tests/support/SimulatedPhc.h, as slow and as inexact as the one
// in a Compute Module 5.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "ReferenceLoop.h"
#include "support/SimulatedPhc.h"

#include <cmath>

using namespace AES67::LinuxPtpd;
using namespace AES67::LinuxPtpd::Tests;

namespace {

constexpr int64_t kWindowNs = 100;
constexpr uint64_t kSomeTime = 1757203200123456789ULL;
constexpr int64_t kMillisecond = 1000000;

struct Bench {
    explicit Bench(uint64_t startNs = kSomeTime, unsigned seed = 1, double startFrequency = 0)
        : phc(startNs, seed), loop(phc, kWindowNs, startFrequency) {}

    SimulatedPhc phc;
    ReferenceLoop loop;
    double unlockedFor = 0;  ///< seconds of the last run() without a lock
    double worstLockedError = 0;

    void run(double seconds) {
        unlockedFor = 0;
        worstLockedError = 0;
        for (int i = 0; i < static_cast<int>(seconds * 100); ++i) {
            phc.advance(10 * kMillisecond);
            loop.service(phc.steadyNow());
            if (loop.status().locked) {
                worstLockedError = std::max(worstLockedError, std::abs(phc.truePhaseError()));
            } else {
                unlockedFor += 0.01;
            }
        }
    }

    bool locksWithin(double seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 100) && !loop.status().locked; ++i) {
            phc.advance(10 * kMillisecond);
            loop.service(phc.steadyNow());
        }
        return loop.status().locked;
    }
};

}  // namespace

TEST_CASE("The pulse is found wherever in the second the clock is") {
    // A PTP clock starts at any time of day. An edge half a millisecond from
    // the second used to be refused as a glitch, so of a thousand boots one
    // could lock.
    for (unsigned seed = 1; seed <= 40; ++seed) {
        const uint64_t start = kSomeTime + seed * 24691357ULL;
        Bench bench(start, seed);
        INFO("seed ", seed);
        REQUIRE(bench.locksWithin(60));
        bench.run(60);
        CHECK(bench.unlockedFor == 0);
        CHECK(bench.worstLockedError < 100);
    }
}

TEST_CASE("A step that lands short is allowed for, and not repeated for ever") {
    Bench bench;
    REQUIRE(bench.locksWithin(60));
    CHECK(bench.phc.steps <= 2);

    // And on a clock that steps exactly one step is enough.
    Bench exact;
    exact.phc.stepShortfallNs = 0;
    exact.phc.stepScatterNs = 0;
    REQUIRE(exact.locksWithin(30));
    CHECK(exact.phc.steps == 1);
}

TEST_CASE("A frequency learned wrong is measured again") {
    // The generator starts with the box and is 3 ppm off at first. What was
    // measured then used to balance the pull towards the pulse, for ever.
    int late = 0;
    for (unsigned seed = 1; seed <= 40; ++seed) {
        Bench bench(kSomeTime + seed * 24691357ULL, seed);
        bench.phc.stepLosesFrequency = seed % 2 == 0;
        bench.phc.periodNs = 1e9 + 3000;
        bench.run(11);
        bench.phc.periodNs = 1e9;
        late += bench.locksWithin(60) ? 0 : 1;
    }
    CHECK(late == 0);

    // And with a pulse that shakes by a microsecond for a minute.
    for (unsigned seed = 1; seed <= 40; ++seed) {
        Bench bench(kSomeTime + seed * 24691357ULL, seed);
        bench.phc.jitterNs = 1000;
        bench.run(60);
        bench.phc.jitterNs = 10;
        late += bench.locksWithin(60) ? 0 : 1;
    }
    CHECK(late == 0);

    // A clock 0.7 ppm off, with nothing else inexact: too little for the servo
    // to correct, and too much for it to get within its reach.
    Bench rare(kSomeTime, 1, -18700);
    rare.phc.jitterNs = 0;
    rare.phc.frequencyNsps = -18700;
    rare.phc.shift(20000 - static_cast<int64_t>(rare.phc.truePhaseError()));
    rare.run(2);
    REQUIRE(rare.phc.steps == 0);
    REQUIRE(rare.loop.status().edges == 1);
    REQUIRE(rare.phc.crystalNsps + rare.loop.status().driftNsps == doctest::Approx(-700));
    CHECK(rare.locksWithin(40));
}

TEST_CASE("It locks with some of the pulses missing, in a pattern or not") {
    // A correction that always falls on the same gap lasts too long every
    // time, and the clock swung from one side of the pulse to the other.
    struct Pattern {
        int missing;
        int ofEvery;
    };
    for (const Pattern& p : {Pattern{1, 2}, Pattern{1, 3}, Pattern{1, 4}, Pattern{2, 4},
                             Pattern{2, 3}, Pattern{2, 5}, Pattern{1, 8}}) {
        INFO(p.missing, " missing of every ", p.ofEvery);
        int late = 0;
        int notBack = 0;
        for (unsigned seed = 1; seed <= 20; ++seed) {
            Bench cold(kSomeTime + seed * 24691357ULL, seed);
            cold.phc.missing = p.missing;
            cold.phc.ofEvery = p.ofEvery;
            cold.phc.pulses = static_cast<int>(seed);
            late += cold.locksWithin(150) ? 0 : 1;

            Bench locked(kSomeTime + seed * 24691357ULL, seed);
            REQUIRE(locked.locksWithin(60));
            locked.phc.missing = p.missing;
            locked.phc.ofEvery = p.ofEvery;
            locked.phc.pulses = static_cast<int>(seed);
            locked.run(20);
            locked.phc.shift(50000);
            locked.run(150);
            notBack += locked.loop.status().locked ? 0 : 1;
        }
        CHECK(late == 0);
        CHECK(notBack == 0);
    }
}

TEST_CASE("An absurd frequency is given up again after a lock, and after silence") {
    for (const bool afterLock : {true, false}) {
        INFO("after a lock: ", afterLock);
        Bench bench(kSomeTime, 1, 100000);
        bench.phc.crystalNsps = 40000;
        bench.phc.frequencyNsps = 100000;
        while (std::abs(bench.loop.status().driftNsps + 40000) > 500) {
            REQUIRE(bench.phc.pulses < 60);
            bench.run(1);
        }
        CHECK(bench.loop.status().rejected >= 10);
        REQUIRE_FALSE(bench.loop.status().locked);
        if (afterLock) REQUIRE(bench.locksWithin(60));

        // What it knows is wrong by more than any two edges may be apart.
        bench.phc.pulse = afterLock;
        bench.phc.crystalNsps = -65000;
        bench.run(5);
        CHECK_FALSE(bench.loop.status().locked);
        bench.phc.pulse = true;
        CHECK(bench.locksWithin(150));
    }
}

TEST_CASE("Ten bad edges after a lock go back to the locked frequency, and then to none") {
    Bench bench(kSomeTime, 1, -18000);
    bench.phc.frequencyNsps = -18000;
    REQUIRE(bench.locksWithin(60));
    bench.run(30);
    const double locked = bench.loop.status().driftNsps;
    REQUIRE(std::abs(locked) > 1000);

    // Edges 500 us more than a second apart are no pulse per second.
    bench.phc.periodNs = 1.0005e9;
    bench.run(14);
    CHECK_FALSE(bench.loop.status().locked);
    CHECK(bench.loop.status().driftNsps == doctest::Approx(locked).epsilon(0.01));
    CHECK(bench.phc.frequencyNsps == bench.loop.status().driftNsps);

    // Ten more, and that one is in doubt as well.
    bench.run(14);
    CHECK(bench.loop.status().driftNsps == 0);
}

TEST_CASE("Near the pulse the clock is slewed and not stepped") {
    // A step lands up to 4.7 ms away, which is no way to correct 20 us.
    for (const int64_t by : {1200L, 20000L, -20000L, 200000L, -1500000L}) {
        Bench bench(kSomeTime, 1, -18000);
        bench.phc.frequencyNsps = -18000;
        bench.phc.shift(static_cast<int64_t>(-bench.phc.truePhaseError()));
        INFO("by ", by);
        REQUIRE(bench.locksWithin(60));
        REQUIRE(bench.phc.steps == 0);
        bench.run(20);
        bench.phc.shift(by);
        double worst = 0;
        for (int i = 0; i < 6000; ++i) {
            bench.phc.advance(10 * kMillisecond);
            bench.loop.service(bench.phc.steadyNow());
            worst = std::max(worst, std::abs(bench.phc.truePhaseError()));
        }
        CHECK(bench.phc.steps == 0);
        // A quarter more: a slew begins up to 250 ms into the second, and the
        // error is reckoned as if the whole second had run at one rate.
        CHECK(worst < static_cast<double>(std::llabs(by)) * 1.25 + 500);
        CHECK(bench.loop.status().locked);
        CHECK(std::abs(bench.phc.truePhaseError()) < 100);
    }
}

TEST_CASE("The frequency is in force after a step and after a restart") {
    // The CM5's clock goes back to its crystal when it is stepped, and may
    // when its interface has been down.
    Bench bench;
    while (bench.phc.steps == 0) {
        bench.phc.advance(10 * kMillisecond);
        bench.loop.service(bench.phc.steadyNow());
    }
    bench.phc.pulse = false;
    bench.run(10);
    CHECK(bench.loop.status().driftNsps == doctest::Approx(-18000).epsilon(0.01));
    CHECK(bench.phc.frequencyNsps == doctest::Approx(-18000).epsilon(0.01));

    bench.phc.frequencyNsps = 0;
    bench.loop.restart(bench.phc.steadyNow(), false);
    CHECK(bench.phc.frequencyNsps == bench.loop.status().driftNsps);
}

TEST_CASE("What was learned under the lock is kept when the pulse moves") {
    Bench bench;
    REQUIRE(bench.locksWithin(60));
    // Slow enough for the servo to follow in its integral, and less than the
    // 1 ppm at which it takes what is there for a new frequency.
    for (int i = 0; i < 160; ++i) {
        bench.phc.crystalNsps += 5;
        bench.run(1);
    }
    REQUIRE(bench.loop.status().locked);
    bench.run(30);
    REQUIRE(bench.loop.status().driftNsps == doctest::Approx(-18800).epsilon(0.005));
    bench.phc.shift(20000);
    // At every edge: a second later it would have been measured again.
    for (int second = 0; second < 6; ++second) {
        bench.run(1);
        CHECK(bench.loop.status().driftNsps == doctest::Approx(-18800).epsilon(0.005));
    }
}

TEST_CASE("A clock that refuses a step has not fallen short of it") {
    Bench bench;
    bench.phc.stepsWork = false;
    bench.run(20);
    CHECK_FALSE(bench.loop.status().locked);
    bench.phc.stepsWork = true;
    REQUIRE(bench.locksWithin(60));
    CHECK(bench.phc.steps <= 2);

    // 10 ms off is what a step could have fallen short by.
    Bench near(kSomeTime - 483500000ULL);
    near.phc.stepsWork = false;
    near.run(10);
    REQUIRE(near.loop.status().offsetNs == doctest::Approx(10e6).epsilon(0.1));
    near.phc.stepsWork = true;
    while (near.phc.steps == 0) near.run(0.01);
    CHECK(std::abs(near.phc.truePhaseError()) < 6000000);
}

TEST_CASE("A clock that refuses a frequency goes on at the one it had") {
    Bench bench;
    while (bench.phc.steps < 2 || std::abs(bench.phc.frequencyNsps + 18000) < 20000) {
        bench.run(0.01);
        REQUIRE_FALSE(bench.loop.status().locked);
    }
    // The end of the slew is refused, and the clock runs on at 118 us a second.
    // Taken for ended, its edges would be too far apart to be believed.
    bench.phc.pulse = false;
    bench.phc.frequencyWorks = false;
    bench.run(5);
    bench.phc.frequencyWorks = true;
    bench.phc.pulse = true;
    const uint64_t dropped = bench.loop.status().rejected;
    bench.run(6);
    CHECK(bench.loop.status().rejected == dropped);
    CHECK(std::abs(bench.phc.truePhaseError()) < 400000);
    CHECK(bench.locksWithin(60));
}

TEST_CASE("It locks over the range of a crystal, and no further") {
    for (const double crystal : {-50000.0, -900.0, 0.0, 900.0, 50000.0}) {
        Bench bench;
        bench.phc.crystalNsps = crystal;
        INFO("crystal ", crystal);
        REQUIRE(bench.locksWithin(90));
        CHECK(bench.loop.status().driftNsps == doctest::Approx(-crystal).epsilon(0.01).scale(1000));
    }
    // 300 ppm is not a crystal.
    Bench tooFar;
    tooFar.phc.crystalNsps = 300000;
    CHECK_FALSE(tooFar.locksWithin(120));
}

TEST_CASE("The clock is touched only right after an edge") {
    // While it is being read, stepped or steered the CM5's clock loses the
    // edge that arrives, and a step loses the one waiting to be read.
    Bench bench;
    REQUIRE(bench.locksWithin(60));
    bench.run(300);
    CHECK(bench.phc.lostToBusy == 0);
    CHECK(bench.loop.status().rejected == 0);
}

TEST_CASE("Edges lost now and then do not unlock it") {
    Bench bench;
    REQUIRE(bench.locksWithin(60));
    for (int round = 0; round < 20; ++round) {
        // Two in a row, whenever in the second they are read.
        bench.phc.pulse = false;
        bench.run(2.0);
        bench.phc.pulse = true;
        bench.run(10.1);
        CHECK(bench.unlockedFor == 0);
    }
    CHECK(bench.worstLockedError < 100);

    // One in twenty at random. Three in a row will come sooner or later, and
    // that is a lock lost and taken again: ten edges and a little more.
    bench.phc.lossProbability = 0.05;
    bench.run(300);
    CHECK(bench.unlockedFor < 15);
    CHECK(bench.worstLockedError < 100);
}

TEST_CASE("A cable taken out unlocks it, and the frequency is held") {
    Bench bench;
    REQUIRE(bench.locksWithin(60));
    bench.run(30);
    const double held = bench.loop.status().driftNsps;
    bench.phc.pulse = false;
    bench.run(3.0);
    CHECK(bench.loop.status().locked);
    bench.run(2.0);
    CHECK_FALSE(bench.loop.status().locked);
    CHECK(bench.loop.status().state() == ClockSourceState::Waiting);
    CHECK(bench.loop.status().secondsSinceEdge > 3.5);
    CHECK(bench.loop.status().driftNsps == held);
    CHECK(bench.phc.frequencyNsps == doctest::Approx(held));
    bench.run(60);
    // The crystal of the simulation does not wander: what is left is what the
    // frequency was measured to.
    CHECK(std::abs(bench.phc.truePhaseError()) < 5000);

    bench.phc.pulse = true;
    CHECK(bench.locksWithin(40));
}

TEST_CASE("A pulse lost in the middle of a slew does not leave the clock running fast") {
    Bench bench;
    // Until it is being slewed: the two steps are done and it is not locked.
    while (bench.phc.steps < 2 || std::abs(bench.phc.frequencyNsps + 18000) < 20000) {
        bench.phc.advance(10 * kMillisecond);
        bench.loop.service(bench.phc.steadyNow());
        REQUIRE_FALSE(bench.loop.status().locked);
    }
    bench.phc.pulse = false;
    bench.run(5);
    CHECK(bench.phc.frequencyNsps == doctest::Approx(-18000).epsilon(0.05));
}

TEST_CASE("A double edge is dropped, near the first or far from it") {
    for (const int64_t after : {5000L, 300000000L, 700000000L}) {
        Bench bench;
        bench.phc.pollNs = 0;  // a clock that reports every edge
        bench.phc.busySteerNs = 0;
        bench.phc.doubleAfterNs = after;
        INFO("after ", after);
        REQUIRE(bench.locksWithin(60));
        bench.phc.doubleProbability = 0.1;
        const uint64_t before = bench.loop.status().rejected;
        bench.run(300);
        CHECK(bench.loop.status().rejected > before + 10);
        CHECK(bench.unlockedFor == 0);
        CHECK(bench.worstLockedError < 100);
    }
}

TEST_CASE("One edge out of place moves nothing") {
    // 20 us is inside what two crystals may differ by in a second, and was
    // taken for a change of frequency.
    for (const int64_t by : {20000L, -20000L, 3000000L, 200000000L}) {
        Bench bench;
        REQUIRE(bench.locksWithin(60));
        bench.run(20);
        bench.phc.displaceNextNs = by;
        bench.run(30);
        INFO("by ", by);
        CHECK(bench.loop.status().rejected == 1);
        CHECK(bench.unlockedFor == 0);
        CHECK(bench.worstLockedError < 100);
    }
}

TEST_CASE("A clock stepped by somebody else is brought back") {
    // By what the CM5 can step it to: exactly on a clock that steps exactly,
    // and then the lock is not even lost.
    Bench exact;
    exact.phc.stepShortfallNs = 0;
    exact.phc.stepScatterNs = 0;
    REQUIRE(exact.locksWithin(30));
    exact.phc.shift(3000000);
    exact.run(10);
    CHECK(exact.unlockedFor == 0);
    CHECK(std::abs(exact.phc.truePhaseError()) < 100);

    // With the CM5's steps it takes longer than an honest lock may last.
    Bench bench;
    REQUIRE(bench.locksWithin(60));
    bench.phc.shift(-3000000);
    bench.run(60);
    CHECK(bench.loop.status().locked);
    CHECK(std::abs(bench.phc.truePhaseError()) < 100);

    // Whole seconds are not the pulse's to say.
    bench.phc.shift(5000000000LL);
    bench.run(30);
    CHECK(std::abs(bench.phc.truePhaseError()) < 100);
}

TEST_CASE("What is no pulse per second is never called a lock") {
    // 48000 Hz through a divider set for 44100, the other way round, two
    // pulses a second, ten, and one that is 1000 ppm off.
    for (const double period : {0.91875e9, 1.0884353741e9, 0.5e9, 0.1e9, 1.001e9}) {
        Bench bench;
        bench.phc.pollNs = 0;
        bench.phc.periodNs = period;
        INFO("period ", period);
        CHECK_FALSE(bench.locksWithin(200));
    }
}

TEST_CASE("A reference that turns into something else is let go") {
    Bench bench;
    bench.phc.pollNs = 0;
    REQUIRE(bench.locksWithin(60));
    bench.phc.doubleAfterNs = 500000000;
    bench.phc.doubleProbability = 1;
    bench.run(15);
    CHECK_FALSE(bench.loop.status().locked);
}

TEST_CASE("The frequency the last run left is kept, and forgotten when it is absurd") {
    Bench kept(kSomeTime, 1, -18000);
    REQUIRE(kept.locksWithin(60));

    Bench fresh;
    REQUIRE(fresh.locksWithin(60));

    // Left at the far end by a program that was killed: nothing looks a
    // second apart until it is put back.
    Bench absurd(kSomeTime, 1, 100000);
    absurd.phc.crystalNsps = 40000;
    absurd.phc.frequencyNsps = 100000;
    CHECK(absurd.locksWithin(90));
}

TEST_CASE("The lock window is changed under the lock, and is the new one") {
    Bench bench;
    REQUIRE(bench.locksWithin(60));
    bench.run(60);
    bench.loop.setLockWindow(50);
    bench.run(60);
    CHECK(bench.unlockedFor == 0);

    // 150 ns of jitter is no lock at 50 ns, and is one at 1000.
    bench.phc.jitterNs = 150;
    bench.run(120);
    CHECK(bench.unlockedFor > 10);
    bench.loop.setLockWindow(1000);
    CHECK(bench.locksWithin(60));
    bench.run(60);
    CHECK(bench.unlockedFor == 0);
}

TEST_CASE("A clock stopped without a carrier is looked for again") {
    Bench bench;
    REQUIRE(bench.locksWithin(60));
    bench.phc.carrier = false;
    bench.run(6);
    // The same stale edge every time is no edge.
    CHECK_FALSE(bench.loop.status().locked);
    bench.phc.carrier = true;
    bench.loop.restart(bench.phc.steadyNow(), true);
    CHECK(bench.locksWithin(60));
    CHECK(bench.phc.arms == 0);
}

TEST_CASE("Edges are asked for again only when none comes, and once") {
    Bench armed;
    armed.loop.restart(armed.phc.steadyNow(), true);
    armed.run(10);
    CHECK(armed.phc.arms == 0);

    // The interface was taken down and up: the driver has forgotten.
    Bench forgotten;
    forgotten.phc.armed = false;
    forgotten.loop.restart(forgotten.phc.steadyNow(), true);
    forgotten.run(2.9);
    CHECK(forgotten.phc.arms == 0);
    CHECK(forgotten.locksWithin(60));
    CHECK(forgotten.phc.arms == 1);

    // No pulse at all looks the same, and is not asked for for ever.
    Bench silent;
    silent.phc.pulse = false;
    silent.loop.restart(silent.phc.steadyNow(), true);
    silent.run(60);
    CHECK(silent.phc.arms == 1);
}
