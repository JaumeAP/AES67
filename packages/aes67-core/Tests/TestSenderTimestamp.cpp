//
// TestSenderTimestamp.cpp
// AES67 Core
//
// RFC 7273 sec 5.2 for a stream that is already running: the clock that locks
// late, the clock that steps, and the ones that only seem to.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPLockedOffset.h"
#include "NetworkEngine/PTP/PTPOffsetTracker.h"
#include "NetworkEngine/RTP/SenderTimestamp.h"

#include <cstdint>
#include <optional>

using AES67::RTP::SenderTimestamp;
using Change = SenderTimestamp::Change;

namespace {

constexpr uint64_t kSecond = 1'000'000'000ULL;
constexpr uint64_t kMs = 1'000'000ULL;

/// 48 kHz, 1 ms: a millisecond is a packet, and the bound is three of them.
SenderTimestamp stereo(uint32_t offset = 0) { return SenderTimestamp(48000, 48, offset); }

} // namespace

TEST_CASE("It starts from the reference, or from the system clock without one") {
    SenderTimestamp timestamp = stereo(1000);
    timestamp.start(2 * kSecond, 9 * kSecond);
    CHECK(timestamp.locked());
    CHECK(timestamp.current() == 97000);
    timestamp.advance();
    CHECK(timestamp.current() == 97048);

    timestamp.start(std::nullopt, 9 * kSecond);
    CHECK_FALSE(timestamp.locked());
    CHECK(timestamp.current() == 433000);
}

TEST_CASE("The first lock is taken at once, however small the difference") {
    SenderTimestamp timestamp = stereo();
    timestamp.start(std::nullopt, 9 * kSecond);

    CHECK(timestamp.check(std::nullopt) == Change::None);
    CHECK(timestamp.current() == 432000);

    uint64_t reference = 0;
    SUBCASE("far") { reference = 2 * kSecond; }
    SUBCASE("a sample away") { reference = 9 * kSecond + 20834; }
    CHECK(timestamp.check(reference) == Change::Locked);
    CHECK(timestamp.locked());
    CHECK(timestamp.current() ==
          AES67::MediaClock::rtpTimestampAt(reference, 48000, 0));
    CHECK(timestamp.check(reference) == Change::None);
}

TEST_CASE("A step is followed once it has lasted, up to the bound it is not") {
    SenderTimestamp timestamp = stereo();
    timestamp.start(2 * kSecond, 0);

    SUBCASE("at the bound, for ever") {
        for (int i = 0; i < 100; ++i) CHECK(timestamp.check(2 * kSecond + 3 * kMs) == Change::None);
        CHECK(timestamp.current() == 96000);
    }
    SUBCASE("a sample past it, forward") {
        for (int i = 0; i < 19; ++i) CHECK(timestamp.check(2 * kSecond + 3 * kMs + 20834) == Change::None);
        CHECK(timestamp.current() == 96000);
        CHECK(timestamp.check(2 * kSecond + 3 * kMs + 20834) == Change::Stepped);
        CHECK(timestamp.current() == 96145);
        CHECK(timestamp.correction() == 145);
    }
    SUBCASE("backward") {
        for (int i = 0; i < 19; ++i) CHECK(timestamp.check(kSecond) == Change::None);
        CHECK(timestamp.check(kSecond) == Change::Stepped);
        CHECK(timestamp.current() == 48000);
        CHECK(timestamp.correction() == -48000);
    }
    SUBCASE("gone again before the twentieth check") {
        for (int i = 0; i < 19; ++i) timestamp.check(5 * kSecond);
        CHECK(timestamp.check(2 * kSecond) == Change::None);
        for (int i = 0; i < 19; ++i) CHECK(timestamp.check(5 * kSecond) == Change::None);
        CHECK(timestamp.current() == 96000);
    }
}

TEST_CASE("A clock that is lost leaves the count alone") {
    SenderTimestamp timestamp = stereo();
    timestamp.start(2 * kSecond, 0);
    for (int i = 0; i < 100; ++i) CHECK(timestamp.check(std::nullopt) == Change::None);
    CHECK(timestamp.locked());
    CHECK(timestamp.current() == 96000);
}

namespace {

/// A sender that is on the air when a clock is set by `step`, with the slave's
/// own tracker behind it. The clocks are arithmetic, a millisecond at a time.
struct SetClock {
    int64_t step;
    int64_t syncEvery;
    bool ofTheMaster{false};
    bool throughTheDaemon{false};
    /// When the step comes after a Sync, in tenths of the time to the next.
    int phase{0};

    /// How often the timestamp is moved.
    int moves() const {
        constexpr auto kTick = static_cast<int64_t>(kMs);
        constexpr int64_t kNow = 1'780'000'000'000'000'000;
        const int64_t stepAt = 20 * syncEvery + phase * syncEvery / 10 + kTick;
        // Neither the daemon's words nor the driver's looks at them are in
        // step with the Syncs, nor with each other.
        const int64_t publishAt = (phase * 37 % 250) * kTick;
        const int64_t pollAt = (phase * 53 % 125) * kTick;

        AES67::PTPOffsetTracker tracker;
        AES67::PTPLockedOffset slave;
        AES67::PTPLockedOffset said;
        AES67::PTPLockedOffset read;
        const auto pass = [](const AES67::PTPLockedOffset& from, AES67::PTPLockedOffset& to) {
            const auto reading = from.read();
            to.publish(reading.offsetNs, reading.deviationNs, reading.locked, reading.inDoubt);
        };
        SenderTimestamp timestamp = stereo();
        bool started = false;
        int moved = 0;
        for (int64_t t = 0; t < stepAt + 30 * syncEvery; t += kTick) {
            const int64_t by = t >= stepAt ? step : 0;
            const int64_t host = kNow + t + (ofTheMaster ? 0 : by);
            const int64_t master = kNow + t + 37 * static_cast<int64_t>(kSecond) +
                                   (ofTheMaster ? by : 0);
            if (t % syncEvery == 0) {
                tracker.add(host, host - master);
                slave.publish(tracker.offsetNs(), tracker.deviationNs(), tracker.locked(),
                              tracker.inDoubt());
            }
            if (t % (250 * kTick) == publishAt) pass(slave, said);
            if (t % (125 * kTick) == pollAt) pass(said, read);

            std::optional<uint64_t> reference;
            if (const auto offset = (throughTheDaemon ? read : slave).lockedOffsetNs()) {
                reference = static_cast<uint64_t>(host - *offset);
            }
            if (!started) {
                if (!reference) continue;
                timestamp.start(reference, 0);
                started = true;
            }
            if (timestamp.checkDue() && timestamp.check(reference) != Change::None) ++moved;
            timestamp.advance();
        }
        REQUIRE(started);
        return moved;
    }
};

}  // namespace

TEST_CASE("Setting this host's clock moves no timestamp, setting the master's moves it once") {
    for (const int64_t step : {4, 5, 9, -5, 20}) {
        for (const int64_t perSecond : {8, 4}) {
            for (const bool throughTheDaemon : {false, true}) {
                for (int phase = 0; phase < 10; ++phase) {
                    CAPTURE(step);
                    CAPTURE(perSecond);
                    CAPTURE(throughTheDaemon);
                    CAPTURE(phase);
                    SetClock clock{step * static_cast<int64_t>(kMs),
                                   static_cast<int64_t>(kSecond) / perSecond};
                    clock.throughTheDaemon = throughTheDaemon;
                    clock.phase = phase;
                    CHECK(clock.moves() == 0);
                    clock.ofTheMaster = true;
                    CHECK(clock.moves() == 1);
                }
            }
        }
    }
}

TEST_CASE("Short packets have a bound of a millisecond") {
    // Three packets of 125 us are 18 samples, which is less.
    SenderTimestamp timestamp(48000, 6, 0);
    timestamp.start(2 * kSecond, 0);
    for (int i = 0; i < 20; ++i) CHECK(timestamp.check(2 * kSecond + kMs) == Change::None);
    for (int i = 0; i < 19; ++i) timestamp.check(2 * kSecond + kMs + 20834);
    CHECK(timestamp.check(2 * kSecond + kMs + 20834) == Change::Stepped);
}

TEST_CASE("The clock is read ten times a second") {
    int due = 0;
    SenderTimestamp timestamp = stereo();
    for (int packet = 0; packet < 1000; ++packet) due += timestamp.checkDue();
    CHECK(due == 10);

    // Never less than once a packet, however long the packet.
    SenderTimestamp slow(48000, 48000, 0);
    CHECK(slow.checkDue());
    CHECK(slow.checkDue());
}
