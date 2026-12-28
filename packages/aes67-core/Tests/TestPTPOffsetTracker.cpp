//
// TestPTPOffsetTracker.cpp
// AES67 Core
//
// When a slave is locked, by how well its offsets (IEEE 1588-2008 sec 11.2)
// agree and never by how large they are. The two clocks are arithmetic here:
// each case says where they start, how fast they run and how late each
// measurement is.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPOffsetTracker.h"

#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <random>
#include <utility>

using AES67::PTPOffsetTracker;
using Outcome = PTPOffsetTracker::Outcome;

namespace {

constexpr int64_t kUs = 1'000;
constexpr int64_t kMs = 1'000'000;
constexpr int64_t kSecond = 1'000'000'000;
constexpr int64_t kSync = kSecond / 8;  // AES67-2018 media profile: 125 ms
/// 2026, in the nanoseconds of the slave's clock.
constexpr int64_t kNow = 1'780'000'000 * kSecond;

/// A slave `offset` ahead of its master, going `ppm` faster than it.
struct Clocks {
    int64_t offset{0};
    double ppm{0.0};
    int64_t interval{kSync};
    int64_t time{kNow};
    int64_t elapsed{0};

    int64_t truth() const { return offset + std::llround(ppm * 1e-6 * static_cast<double>(elapsed)); }
    Outcome next(PTPOffsetTracker& tracker, int64_t late = 0) {
        time += interval;
        elapsed += interval;
        return tracker.add(time, truth() + late);
    }
    /// The slave's own clock is set: its time moves and the offset with it.
    void setSlave(int64_t by) {
        time += by;
        offset += by;
    }
};

/// How late measurements are, in nanoseconds. The standard fixes the numbers of
/// its generators and not those of its distributions, which are computed here so
/// that every library gives the tracker the same ones.
class Lateness {
public:
    /// Anywhere between the two, all as likely.
    int64_t between(int64_t least, int64_t most) {
        return least + std::llround(unit() * static_cast<double>(most - least));
    }
    /// A normal distribution around 0 (Box and Muller).
    int64_t normal(double deviation) {
        const double radius = deviation * std::sqrt(-2.0 * std::log(unit()));
        return std::llround(radius * std::cos(2.0 * 3.14159265358979 * unit()));
    }
    /// What a queue does: never early, seldom long.
    int64_t queue(double mean) { return std::llround(-mean * std::log(unit())); }

private:
    /// Between 0 and 1 and never either.
    double unit() { return (static_cast<double>(random_() >> 11) + 0.5) * 0x1p-53; }

    std::mt19937_64 random_{1588};
};

/// Measurements until it is locked, or -1.
int untilLocked(PTPOffsetTracker& tracker, Clocks& clocks, int most = 100) {
    for (int n = 1; n <= most; ++n) {
        clocks.next(tracker);
        if (tracker.locked()) return n;
    }
    return -1;
}

}  // namespace

TEST_CASE("It locks after eight that agree, whatever the size of the offset") {
    int64_t offset = 0;
    SUBCASE("none") {}
    SUBCASE("a master on TAI") { offset = -37 * kSecond; }
    SUBCASE("a slave on TAI") { offset = 37 * kSecond; }
    SUBCASE("a master that counts from zero") { offset = kNow; }
    SUBCASE("a slave that counts from zero") { offset = -kNow; }

    PTPOffsetTracker tracker;
    Clocks clocks;
    clocks.offset = offset;
    // It starts at the first one and not on its way there from zero.
    clocks.next(tracker);
    CHECK(tracker.offsetNs() == offset);
    CHECK_FALSE(tracker.locked());
    // One measurement says nothing of how steady they are, and that is not a 0.
    CHECK_FALSE(tracker.deviationNs().has_value());
    CHECK(untilLocked(tracker, clocks) == 7);
    CHECK(tracker.offsetNs() == offset);
    CHECK(tracker.deviationNs() == 0);
}

TEST_CASE("A drift of 200 ppm neither unlocks it nor biases it") {
    // An average of eight would be 87.5 us behind at 8 Syncs a second.
    for (const double ppm : {200.0, -200.0}) {
        for (const int64_t interval : {kSecond / 16, kSync, kSecond, 2 * kSecond}) {
            for (const int64_t offset : {int64_t{0}, -37 * kSecond, kNow}) {
                CAPTURE(ppm);
                CAPTURE(interval);
                CAPTURE(offset);
                PTPOffsetTracker tracker;
                Clocks clocks{offset, ppm, interval};
                REQUIRE(untilLocked(tracker, clocks) == 8);
                int64_t worst = 0;
                for (int i = 0; i < 5000; ++i) {
                    REQUIRE(clocks.next(tracker) == Outcome::Agreed);
                    REQUIRE(tracker.locked());
                    worst = std::max<int64_t>(worst, std::llabs(tracker.offsetNs() - clocks.truth()));
                }
                CHECK(worst <= 1);
                CHECK(tracker.rate() * 1e6 == doctest::Approx(ppm).epsilon(0.001));
            }
        }
    }
}

TEST_CASE("Jitter is smoothed, reported, and leaves no bias behind") {
    // Late by a tenth of a millisecond, one standard deviation, while drifting.
    Lateness jitter;
    PTPOffsetTracker tracker;
    Clocks clocks{-37 * kSecond, 200.0};
    for (int i = 0; i < 100; ++i) clocks.next(tracker, jitter.normal(100.0 * kUs));
    REQUIRE(tracker.locked());

    constexpr int kMany = 20000;
    double error = 0.0;
    double squares = 0.0;
    double deviation = 0.0;
    for (int i = 0; i < kMany; ++i) {
        clocks.next(tracker, jitter.normal(100.0 * kUs));
        REQUIRE(tracker.locked());
        const auto off = static_cast<double>(tracker.offsetNs() - clocks.truth());
        error += off / kMany;
        squares += off * off / kMany;
        deviation += static_cast<double>(tracker.deviationNs().value()) / kMany;
    }
    // The end of a line through n points has (4n - 2) / (n (n + 1)) of the
    // variance of one: 0.645 of the deviation for eight.
    CHECK(std::sqrt(squares) == doctest::Approx(64.5 * kUs).epsilon(0.05));
    CHECK(std::abs(error) < 3.0 * kUs);
    // Within the 4 % that the root of a mean over six degrees of freedom is low.
    CHECK(deviation == doctest::Approx(96.0 * kUs).epsilon(0.03));
}

TEST_CASE("One that is late is left out and the lock stays") {
    PTPOffsetTracker tracker;
    Clocks clocks{-37 * kSecond, 50.0};
    REQUIRE(untilLocked(tracker, clocks) == 8);
    const int64_t before = tracker.offsetNs();
    CHECK(clocks.next(tracker, 5 * kMs) == Outcome::LeftOut);
    CHECK(tracker.offsetNs() == before);
    CHECK(tracker.locked());
    CHECK(clocks.next(tracker, 9 * kMs) == Outcome::LeftOut);
    CHECK(clocks.next(tracker) == Outcome::Agreed);
    CHECK(tracker.locked());
    CHECK(std::llabs(tracker.offsetNs() - clocks.truth()) <= 1);

    // The tolerance is a millisecond from where the line has it.
    PTPOffsetTracker still;
    Clocks steady;
    REQUIRE(untilLocked(still, steady) == 8);
    CHECK(steady.next(still, kMs + 1) == Outcome::LeftOut);
    CHECK(steady.next(still, kMs) == Outcome::Agreed);
}

TEST_CASE("A step is told at the third and is locked again at the eighth") {
    int64_t step = 0;
    bool ofTheSlave = false;
    SUBCASE("the master forward") { step = -5 * kMs; }
    SUBCASE("the master back") { step = 20 * kMs; }
    SUBCASE("the master a leap second") { step = -kSecond; }
    SUBCASE("the master starts again at zero") { step = kNow; }
    SUBCASE("this host forward") { step = 3600 * kSecond; ofTheSlave = true; }
    SUBCASE("this host back") { step = -3600 * kSecond; ofTheSlave = true; }

    PTPOffsetTracker tracker;
    Clocks clocks{37 * kSecond, 100.0};
    REQUIRE(untilLocked(tracker, clocks) == 8);
    for (int i = 0; i < 100; ++i) clocks.next(tracker);
    if (ofTheSlave) {
        clocks.setSlave(step);
    } else {
        clocks.offset += step;
    }

    CHECK(clocks.next(tracker) == Outcome::LeftOut);
    CHECK(clocks.next(tracker) == Outcome::LeftOut);
    CHECK(tracker.locked());
    CHECK(clocks.next(tracker) == Outcome::Restarted);
    CHECK_FALSE(tracker.locked());
    // Nothing of the time before the step is in it.
    CHECK(std::llabs(tracker.offsetNs() - clocks.truth()) <= 1);
    for (int i = 4; i <= 7; ++i) {
        CHECK(clocks.next(tracker) == Outcome::Agreed);
        CHECK_FALSE(tracker.locked());
    }
    clocks.next(tracker);
    CHECK(tracker.locked());
    CHECK(std::llabs(tracker.offsetNs() - clocks.truth()) <= 1);
}

TEST_CASE("A step that looks like a queue is told at the eighth") {
    PTPOffsetTracker tracker;
    Clocks clocks{-37 * kSecond, 100.0};
    REQUIRE(untilLocked(tracker, clocks) == 8);
    const int64_t before = tracker.offsetNs();
    clocks.offset += 5 * kMs;
    for (int i = 1; i <= 7; ++i) {
        CHECK(clocks.next(tracker) == Outcome::LeftOut);
        CHECK(tracker.locked());
        CHECK(tracker.offsetNs() == before);
        // Two may be late by chance; three that agree may be a step.
        CHECK(tracker.inDoubt() == (i >= 3));
    }
    // Eight of them agree already, and still it says once that it is not locked.
    CHECK(clocks.next(tracker) == Outcome::Restarted);
    CHECK_FALSE(tracker.locked());
    CHECK_FALSE(tracker.inDoubt());
    CHECK(std::llabs(tracker.offsetNs() - clocks.truth()) <= 1);
    clocks.next(tracker);
    CHECK(tracker.locked());
}

TEST_CASE("With Syncs far apart the first one left out is a doubt already") {
    // Three would be 1.5 s at two a second, and 3 s at one.
    struct Kind {
        int64_t interval;
        int doubtAt;
    };
    for (const Kind kind : {Kind{kSecond / 8, 3}, Kind{199 * kMs, 3}, Kind{200 * kMs, 1},
                            Kind{kSecond / 2, 1}, Kind{kSecond, 1}, Kind{2 * kSecond, 1}}) {
        CAPTURE(kind.interval);
        PTPOffsetTracker tracker;
        Clocks clocks{-37 * kSecond, 100.0, kind.interval};
        // Not locked yet, there is nothing to doubt.
        for (int i = 0; i < 6; ++i) clocks.next(tracker);
        CHECK(clocks.next(tracker, 5 * kMs) == Outcome::LeftOut);
        CHECK_FALSE(tracker.inDoubt());
        REQUIRE(untilLocked(tracker, clocks) > 0);
        CHECK_FALSE(tracker.inDoubt());

        clocks.offset += 5 * kMs;
        for (int i = 1; i <= 7; ++i) {
            CHECK(clocks.next(tracker) == Outcome::LeftOut);
            CHECK(tracker.locked());
            CHECK(tracker.inDoubt() == (i >= kind.doubtAt));
        }
        CHECK(clocks.next(tracker) == Outcome::Restarted);
        CHECK_FALSE(tracker.inDoubt());

        // One that was only late: the next that is not ends the doubt.
        REQUIRE(untilLocked(tracker, clocks) > 0);
        CHECK(clocks.next(tracker, 5 * kMs) == Outcome::LeftOut);
        CHECK(tracker.inDoubt() == (kind.doubtAt == 1));
        CHECK(clocks.next(tracker) == Outcome::Agreed);
        CHECK_FALSE(tracker.inDoubt());
        CHECK(tracker.locked());
    }
}

TEST_CASE("Three late in a row are a step only while there is no lock to lose") {
    PTPOffsetTracker locked;
    Clocks a{-37 * kSecond};
    REQUIRE(untilLocked(locked, a) == 8);
    for (int i = 0; i < 3; ++i) CHECK(a.next(locked, 1500 * kUs) == Outcome::LeftOut);
    CHECK(locked.locked());
    CHECK(locked.inDoubt());
    CHECK(a.next(locked) == Outcome::Agreed);
    CHECK_FALSE(locked.inDoubt());
    // Late by different amounts, they say nothing of a step.
    for (const int64_t late : {2 * kMs, 5 * kMs, 8 * kMs, 3 * kMs, 6 * kMs}) {
        CHECK(a.next(locked, late) == Outcome::LeftOut);
        CHECK_FALSE(locked.inDoubt());
    }
    CHECK(locked.locked());

    PTPOffsetTracker starting;
    Clocks b{-37 * kSecond};
    for (int i = 0; i < 7; ++i) b.next(starting);
    b.next(starting, 1500 * kUs);
    b.next(starting, 1500 * kUs);
    CHECK(b.next(starting, 1500 * kUs) == Outcome::Restarted);
}

TEST_CASE("It stays locked through the jitter of a host and the queues of a network") {
    // Both are late: a normal one around some mean, which is all in the offset,
    // and an exponential one, whose size is its mean.
    struct Kind {
        bool queued;
        int64_t size;
        double floor;  ///< of the time locked
    };
    for (const Kind kind : {Kind{false, 50 * kUs, 0.999}, Kind{false, 200 * kUs, 0.999},
                            Kind{true, 300 * kUs, 0.999}, Kind{true, 500 * kUs, 0.995},
                            Kind{true, kMs, 0.90}}) {
        for (const int64_t rate : {8, 16, 32, 128}) {
            CAPTURE(kind.queued);
            CAPTURE(kind.size);
            CAPTURE(rate);
            Lateness late;
            const auto size = static_cast<double>(kind.size);
            PTPOffsetTracker tracker;
            Clocks clocks{-37 * kSecond, 50.0, kSecond / rate};
            constexpr int kMany = 100000;
            int locked = 0;
            for (int i = 0; i < kMany; ++i) {
                clocks.next(tracker, kind.queued ? late.queue(size) : late.normal(size));
                locked += tracker.locked() ? 1 : 0;
            }
            CHECK(static_cast<double>(locked) / kMany >= kind.floor);
        }
    }
}

TEST_CASE("Far between, Syncs lose the lock to neither the drift nor the queues") {
    // 200 ppm over 2 s is 0.4 ms of the tolerance, and a queue takes from what
    // is left. A line through eight Syncs does not say how much of it is drift.
    struct Kind {
        int64_t size;
        double floor;  ///< of the time locked
        double wrong;  ///< the most of that time over a millisecond out
    };
    for (const Kind kind : {Kind{300 * kUs, 0.999, 0.002}, Kind{500 * kUs, 0.995, 0.02},
                            Kind{kMs, 0.90, 0.15}}) {
        for (const int64_t interval : {kSecond / 4, kSecond / 2, kSecond, 2 * kSecond}) {
            for (const double ppm : {-200.0, -50.0, 50.0, 200.0}) {
                CAPTURE(kind.size);
                CAPTURE(interval);
                CAPTURE(ppm);
                Lateness late;
                PTPOffsetTracker tracker;
                Clocks clocks{-37 * kSecond, ppm, interval};
                constexpr int kMany = 100000;
                int locked = 0;
                int wrong = 0;
                for (int i = 0; i < kMany; ++i) {
                    clocks.next(tracker, late.queue(static_cast<double>(kind.size)));
                    if (!tracker.locked()) continue;
                    ++locked;
                    // What a queue adds on average is in the offset: no filter
                    // can tell it from the clocks' own.
                    const int64_t off = tracker.offsetNs() - clocks.truth() - kind.size;
                    wrong += std::llabs(off) > kMs ? 1 : 0;
                }
                CHECK(static_cast<double>(locked) / kMany >= kind.floor);
                CHECK(static_cast<double>(wrong) / locked <= kind.wrong);
            }
        }
    }
}

TEST_CASE("The rate the clocks had does not cost the lock once they have another") {
    // The frequency of one of them is corrected, behind the same master, with
    // 0.5 ms of queues and one Sync a second.
    Lateness late;
    int locked = 0;
    constexpr int kRuns = 100;
    constexpr int kAfter = 600;
    for (int run = 0; run < kRuns; ++run) {
        PTPOffsetTracker tracker;
        Clocks clocks{-37 * kSecond, 500.0, kSecond};
        for (int i = 0; i < 1000; ++i) clocks.next(tracker, late.queue(500.0 * kUs));
        clocks.offset = clocks.truth();
        clocks.elapsed = 0;
        clocks.ppm = 0.0;
        for (int i = 0; i < kAfter; ++i) {
            clocks.next(tracker, late.queue(500.0 * kUs));
            locked += tracker.locked() ? 1 : 0;
        }
    }
    // 94 % with a mean that keeps the old one until it has forgotten it.
    CHECK(static_cast<double>(locked) / (kRuns * kAfter) >= 0.97);
}

TEST_CASE("A first measurement that was wrong does not hold it up") {
    PTPOffsetTracker tracker;
    Clocks clocks{-37 * kSecond};
    clocks.next(tracker, 20 * kMs);
    CHECK(untilLocked(tracker, clocks) == 8);
    CHECK(tracker.offsetNs() == clocks.offset);
}

TEST_CASE("An offset that wanders is never locked to") {
    // Two per cent of a second either way, at random, and a sway of the same
    // size that is smooth from one to the next.
    Lateness anywhere;
    PTPOffsetTracker noise;
    PTPOffsetTracker sway;
    Clocks a{-37 * kSecond};
    Clocks b{-37 * kSecond};
    for (int i = 0; i < 20000; ++i) {
        a.next(noise, anywhere.between(-20 * kMs, 20 * kMs));
        CHECK_FALSE(noise.locked());
        b.next(sway, std::llround(20.0 * kMs * std::sin(2.0 * 3.14159265 * i / 16.0)));
        CHECK_FALSE(sway.locked());
    }
}

TEST_CASE("Nor is one that runs away in a straight line") {
    // No crystal is a thousandth fast, let alone three.
    PTPOffsetTracker tracker;
    Clocks clocks{0, 3000.0};
    CHECK(untilLocked(tracker, clocks, 1000) == -1);
    // Nor with jitter on it, which makes the slope less certain.
    for (const auto& [interval, size] :
         {std::pair{kSync, 100.0 * kUs}, std::pair{kSecond / 128, 5.0 * kUs}}) {
        CAPTURE(interval);
        Lateness jitter;
        PTPOffsetTracker shaken;
        Clocks running{0, 3000.0, interval};
        for (int i = 0; i < 20000; ++i) {
            running.next(shaken, jitter.normal(size));
            REQUIRE_FALSE(shaken.locked());
        }
    }
    // The same clock at a rate there is.
    PTPOffsetTracker slower;
    Clocks possible{0, 700.0};
    CHECK(untilLocked(slower, possible) == 8);
}

TEST_CASE("A lock is lost when they stop agreeing with it and with each other") {
    PTPOffsetTracker tracker;
    Clocks clocks{kNow};
    REQUIRE(untilLocked(tracker, clocks) == 8);
    for (int i = 1; i <= 7; ++i) {
        clocks.next(tracker, (i % 2 != 0 ? 1 : -1) * i * 10 * kMs);
        CHECK(tracker.locked());
    }
    clocks.next(tracker, -80 * kMs);
    CHECK_FALSE(tracker.locked());
    CHECK(untilLocked(tracker, clocks) == 8);
    CHECK(tracker.offsetNs() == clocks.offset);
}

TEST_CASE("The ends of the 64 bits are offsets like any other") {
    PTPOffsetTracker tracker;
    for (int i = 0; i < 8; ++i) tracker.add(INT64_MIN + i, INT64_MAX);
    CHECK(tracker.locked());
    CHECK(tracker.offsetNs() == INT64_MAX);
    // Further away than a difference can say.
    CHECK(tracker.add(INT64_MAX, INT64_MIN) == Outcome::LeftOut);
    CHECK(tracker.add(INT64_MAX, INT64_MIN) == Outcome::LeftOut);
    CHECK(tracker.add(INT64_MAX, INT64_MIN) == Outcome::Restarted);
    CHECK(tracker.offsetNs() == INT64_MIN);
    CHECK_FALSE(tracker.locked());

    tracker.reset();
    CHECK(tracker.offsetNs() == 0);
}
