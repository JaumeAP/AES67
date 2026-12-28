//
// TestPlayoutTiming.cpp
// AES67 core
//
// The rate the playing thread runs at (RateMatcher), what it does at the ends
// of the device's ring (RingGuard), and both over several minutes of a stream,
// with the schedule the receiver plays by (PlayoutSchedule). The minutes are
// counted and not waited for: no clock, no thread and no socket.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/PlayoutCursor.h"
#include "NetworkEngine/RTP/PlayoutSchedule.h"
#include "NetworkEngine/RTP/RateMatcher.h"
#include "NetworkEngine/RTP/RingGuard.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

using AES67::RTP::PlayoutCursor;
using AES67::RTP::PlayoutSchedule;
using AES67::RTP::RateMatcher;
using AES67::RTP::RingGuard;

namespace {

double adjustmentFor(uint64_t cushion, uint64_t waiting) {
    RateMatcher matcher(cushion);
    for (uint32_t i = 0; i < RateMatcher::kWindowPackets; ++i) matcher.observe(waiting);
    return matcher.adjustment();
}

// ============================================================================
// Several minutes of a stream
// ============================================================================

// What the driver has: a ring of 8192 frames, of which a device that reads 512
// at a time gets 2048, at 48 kHz, and a cushion of six packets in a jitter
// buffer of 256.
constexpr double kRate = 48000.0;
constexpr size_t kRing = 8192;
constexpr size_t kRoom = 2048;
constexpr size_t kBlock = 512;
constexpr uint64_t kCushion = 6;
constexpr uint64_t kSlots = 256;

/// From starting to the point where everything has settled.
constexpr double kSettled = 2.0;

struct Outcome {
    int shortReads{0};              ///< reads that found less than a block
    int skips{0};                   ///< the cursor gave positions up
    int dry{0};                     ///< no packet was waiting when one was due
    size_t dropped{0};              ///< frames the guard left out
    std::vector<double> recoveries; ///< when the ring was put back in the middle
    uint64_t fewest{kSlots};        ///< packets waiting, at the least
    uint64_t most{0};               ///< and at the most

    // What is left in the ring by a read, which is the latency it adds: on
    // average over the ten seconds before the first recovery and after it.
    double levelBefore{0};
    double levelAfter{0};
};

/// A sender whose clock is `ppm` faster than the reader's. The playing thread
/// is woken by the reader's clock, as both are the same machine's. `sign` is
/// what the rate adjustment is multiplied by: 1, or -1 to turn it round. Not
/// `guarded`, the ring takes what fits and nobody looks after it.
///
/// Everything is counted from kSettled on.
Outcome play(int frames, double ppm, double seconds, double sign = 1.0, bool guarded = true,
             size_t block = kBlock, size_t capacity = kRing) {
    const double packetTime = frames / kRate;
    const double sentEvery = packetTime / (1.0 + ppm * 1e-6);
    const double readEvery = static_cast<double>(block) / kRate;

    PlayoutSchedule schedule(kCushion, kSlots,
                             std::chrono::nanoseconds(std::llround(packetTime * 1e9)));
    RingGuard guard(capacity);
    Outcome outcome;
    std::vector<std::pair<double, size_t>> levels;   // when, and what a read left

    // Up to 0.8 of a packet late, never the same twice running and never out
    // of order: what a network does to a stream.
    uint64_t sent = 0;
    const auto arrival = [&](uint64_t number) {
        return static_cast<double>(number) * sentEvery +
               packetTime * 0.1 * static_cast<double>((number * 5) % 9);
    };

    size_t ring = 0;
    double due = packetTime * 0.37;     // no phase in common with the sender
    double nextRead = readEvery * 0.61;
    while (due < seconds) {
        while (nextRead <= due) {
            const size_t got = std::min(ring, block);
            ring -= got;
            levels.emplace_back(nextRead, ring);
            if (nextRead > kSettled && got < block) ++outcome.shortReads;
            nextRead += readEvery;
        }
        while (arrival(sent) <= due) ++sent;

        const PlayoutSchedule::Turn turn = schedule.next(sent, /*runStart=*/1);
        const PlayoutCursor::Step& step = turn.step;
        const bool settled = due > kSettled;
        if (settled && step.skipped) ++outcome.skips;
        if (settled && step.action == PlayoutCursor::Action::Underrun) ++outcome.dry;
        if (settled && step.action != PlayoutCursor::Action::Wait) {
            outcome.fewest = std::min(outcome.fewest, step.waiting);
            outcome.most = std::max(outcome.most, step.waiting);
        }
        const size_t length = static_cast<size_t>(frames);
        if (step.action == PlayoutCursor::Action::Play && !guarded) {
            ring = std::min(ring + length, capacity);
        } else if (step.action == PlayoutCursor::Action::Play) {
            const RingGuard::Step write = guard.next(ring, length);
            ring += write.silence + (write.drop ? 0 : length);
            // Not a REQUIRE for each packet: there are a hundred million.
            if (ring > capacity) FAIL("the ring holds " << ring << " of " << capacity);
            if (settled && write.drop) outcome.dropped += length;
            if (settled && (write.underrun || write.overrun)) outcome.recoveries.push_back(due);
        }
        const double interval = std::chrono::duration<double>(turn.untilNext).count();
        due += packetTime + sign * (interval - packetTime);
    }

    if (!outcome.recoveries.empty()) {
        const double first = outcome.recoveries.front();
        const auto average = [&levels](double from, double to) {
            double sum = 0.0;
            double count = 0.0;
            for (const auto& [when, level] : levels) {
                if (when < from || when >= to) continue;
                sum += static_cast<double>(level);
                ++count;
            }
            return count > 0.0 ? sum / count : 0.0;
        };
        outcome.levelBefore = average(first - 10.0, first);
        // A second for the packets that are left out to have been.
        outcome.levelAfter = average(first + 1.0, first + 11.0);
    }
    return outcome;
}

} // namespace

// ============================================================================
// RateMatcher
// ============================================================================

TEST_CASE("More waiting than the cushion shortens the interval, fewer lengthens it") {
    CHECK(adjustmentFor(6, 6) == doctest::Approx(0.0));
    CHECK(adjustmentFor(6, 8) == doctest::Approx(-0.002));
    CHECK(adjustmentFor(6, 3) == doctest::Approx(0.003));
}

TEST_CASE("The rate never goes further than its limit") {
    CHECK(adjustmentFor(6, 200) == doctest::Approx(-0.005));
    CHECK(adjustmentFor(100, 0) == doctest::Approx(0.005));
}

TEST_CASE("The rate follows an average, and forgets it") {
    RateMatcher matcher(6);
    for (uint32_t i = 0; i + 1 < RateMatcher::kWindowPackets; ++i) matcher.observe(8);
    CHECK(matcher.adjustment() == doctest::Approx(0.0));
    matcher.observe(8);
    CHECK(matcher.adjustment() == doctest::Approx(-0.002));

    // One early and one late, over and over, are no reason to change.
    for (uint32_t i = 0; i < RateMatcher::kWindowPackets; ++i) matcher.observe(i % 2 ? 5 : 7);
    CHECK(matcher.adjustment() == doctest::Approx(0.0));
}

// ============================================================================
// RingGuard
// ============================================================================

TEST_CASE("A ring that a device has emptied is filled to the middle, once") {
    RingGuard guard(2048);
    // Reads of 512 that leave something, twice, and then one that does not.
    CHECK(guard.next(560, 48).silence == 0);
    CHECK(guard.next(96, 48).silence == 0);
    CHECK(guard.next(592, 48).silence == 0);
    CHECK(guard.next(128, 48).silence == 0);
    CHECK(guard.next(464, 48).silence == 0);

    const RingGuard::Step step = guard.next(0, 48);
    CHECK(step.underrun);
    CHECK_FALSE(step.drop);
    // 768 below what a read leaves, 512 read, 768 above what it finds.
    CHECK(step.silence == 768);

    CHECK_FALSE(guard.next(816, 48).underrun);
}

TEST_CASE("A reader that takes whatever there is gets nothing put in front") {
    RingGuard guard(2048);
    for (int i = 0; i < 100; ++i) {
        const RingGuard::Step step = guard.next(0, 48);
        CHECK(step.silence == 0);
        CHECK_FALSE(step.underrun);
        CHECK_FALSE(step.drop);
    }
    // Nor when it is caught once between two of its reads.
    CHECK(guard.next(20, 48).silence == 0);
    CHECK(guard.next(0, 48).silence == 0);
    CHECK(guard.next(0, 48).silence == 0);
}

TEST_CASE("The room for a reader is two of its blocks, and 2048 frames at least") {
    CHECK(RingGuard::roomFor(256) == 2048);
    CHECK(RingGuard::roomFor(1024) == 2048);
    CHECK(RingGuard::roomFor(1500) == 3000);
}

TEST_CASE("A full ring gives up whole packets until it is back in the middle") {
    RingGuard guard(2048);
    CHECK_FALSE(guard.next(0, 1024).drop);
    CHECK_FALSE(guard.next(512, 1488).drop);    // read 512, and 2000 now
    REQUIRE(guard.next(2000, 48).drop == false);

    RingGuard::Step step = guard.next(2048, 48);
    CHECK(step.drop);
    CHECK(step.overrun);

    // 768 frames, which is sixteen packets, and one overrun for all of them.
    int dropped = 1;
    size_t level = 2048;
    while ((step = guard.next(level, 48)).drop) {
        CHECK_FALSE(step.overrun);
        ++dropped;
        if (dropped == 8) level -= 512;
    }
    CHECK(dropped == 16);
}

TEST_CASE("A full ring that a read empties takes the next packet") {
    // Nothing is ever left behind, so how much is read is never known.
    RingGuard guard(2048);
    REQUIRE_FALSE(guard.next(0, 2016).drop);
    REQUIRE(guard.next(2016, 48).drop);
    CHECK_FALSE(guard.next(0, 48).drop);
}

TEST_CASE("The room is what the reads need, however large the ring") {
    RingGuard guard(8192);
    // Reads of 512, twice, from a ring that then fills to 2048.
    CHECK_FALSE(guard.next(0, 1024).drop);
    CHECK_FALSE(guard.next(512, 1024).drop);
    CHECK_FALSE(guard.next(1024, 976).drop);
    CHECK(guard.next(2016, 48).drop);
}

namespace {

/// A guard and the ring it looks after, written 48 frames at a time.
struct GuardedRing {
    RingGuard guard{8192};
    size_t level{0};

    bool write() {
        const RingGuard::Step step = guard.next(level, 48);
        level += step.silence + (step.drop ? 0 : 48);
        return !step.drop;
    }
    /// One read of `frames`, of which something is left behind.
    void read(size_t frames) {
        while (level < frames + 96) REQUIRE(write());
        level -= frames;
    }
    /// How much is in the ring when a packet is first left out.
    size_t fill() {
        while (write()) {}
        return level;
    }
    /// Reads of these sizes in turn, each when its time has come, `rounds`
    /// times over. How many frames they asked for and did not get.
    size_t play(const std::vector<size_t>& sizes, int rounds) {
        size_t missing = 0;
        for (int round = 0; round < rounds; ++round) {
            for (const size_t frames : sizes) {
                for (due += frames; due >= 48; due -= 48) write();
                const size_t got = std::min(level, frames);
                level -= got;
                missing += frames - got;
            }
        }
        return missing;
    }
    size_t due{0};
};

} // namespace

TEST_CASE("A reader that stalls once does not enlarge the room") {
    // Three reads of 512 between two packets, as one that was held up makes.
    GuardedRing ring;
    for (const size_t frames : {512, 512, 1536, 512, 512}) ring.read(frames);
    CHECK(ring.fill() <= 2048);

    // The same from the start, and one or two reads in turn between packets.
    GuardedRing early;
    for (const size_t frames : {1536, 512, 512}) early.read(frames);
    CHECK(early.fill() <= 2048);
    GuardedRing uneven;
    for (const size_t frames : {128, 256, 128, 256, 128}) uneven.read(frames);
    CHECK(uneven.fill() <= 2048);

    // A size that comes again is how much the device reads.
    GuardedRing larger;
    for (const size_t frames : {512, 512, 1536, 1536}) larger.read(frames);
    CHECK(larger.fill() > 3072 - 48);
    CHECK(larger.level <= 3072);
}

TEST_CASE("A device that comes back reading more at a time is given the room") {
    // The stream goes on while nobody reads: another client keeps it running.
    for (const size_t frames : {2048, 4096}) {
        CAPTURE(frames);
        GuardedRing ring;
        ring.play({512}, 100);
        ring.fill();
        const size_t settling = ring.play({frames}, 6);
        CHECK(settling <= 2 * frames);
        CHECK(ring.play({frames}, 1000) == 0);
    }

    // One that stalls for longer than the room and catches up is the same
    // reader as before, in the same room.
    GuardedRing ring;
    ring.play({512}, 100);
    ring.fill();
    ring.level = 0;
    ring.play({512}, 4);
    CHECK(ring.fill() <= 2048);
}

TEST_CASE("What waits for the first read is no more than the least room") {
    // It is played first, late by all that waited.
    GuardedRing ring;
    CHECK(ring.fill() <= 2048);

    // A device that takes all of it may read more at a time than that.
    ring.level = 0;
    while (ring.level < 4096) REQUIRE(ring.write());
}

TEST_CASE("A reader that says what it wants gets that, however it reads") {
    // 200 left after a read and 3000 at the most, from a ring of 8192.
    GuardedRing ring{RingGuard(8192, {200, 3000})};
    // Reads of 100 would have been taken for one that needs 2048 and no more.
    for (const size_t frames : {100, 100, 100}) ring.read(frames);
    CHECK(ring.fill() > 3000 - 48);
    CHECK(ring.level <= 3000);

    // Run dry, it is filled to what should be left and not to the middle.
    RingGuard guard(8192, {200, 3000});
    for (const size_t level : {560, 96, 592, 128, 464}) CHECK(guard.next(level, 48).silence == 0);
    const RingGuard::Step step = guard.next(0, 48);
    CHECK(step.underrun);
    CHECK(step.silence == 200);
}

TEST_CASE("A ring nobody reads stays full, and that is one overrun") {
    RingGuard guard(2048);
    size_t level = 0;
    int overruns = 0;
    for (int i = 0; i < 1000; ++i) {
        const RingGuard::Step step = guard.next(level, 48);
        overruns += step.overrun;
        if (!step.drop) level += 48;
    }
    CHECK(level == 2016);
    CHECK(overruns == 1);
}

// ============================================================================
// All of it together
// ============================================================================

TEST_CASE("After the machine stood still the packets that wait are played at once") {
    // 50 ms, and the playing thread is the first to run again: fifty turns
    // find nothing, and then there are fifty packets.
    for (const uint64_t cushion : {uint64_t{1}, kCushion}) {
        CAPTURE(cushion);
        const auto packetTime = std::chrono::nanoseconds(1'000'000);
        PlayoutSchedule schedule(cushion, kSlots, packetTime);
        uint64_t newest = cushion - 1;
        std::chrono::nanoseconds due{0};
        int played = 0;
        const auto turn = [&] {
            const PlayoutSchedule::Turn now = schedule.next(newest, 1);
            due += now.untilNext;
            played += now.step.action == PlayoutCursor::Action::Play;
            return now;
        };
        for (int i = 0; i < 1000; ++i) {
            ++newest;
            turn();
        }
        REQUIRE(played == 1000);

        const auto stalled = due;
        for (int i = 0; i < 50; ++i) turn();
        newest += 50;
        for (int i = 0; i < 50; ++i) {
            ++newest;
            const auto before = due;
            // All that is due now, and one that is not.
            while (turn().untilNext == std::chrono::nanoseconds(0)) {}
            CHECK(due > before);
        }
        // As many as in 100 ms without the stall, and in the same time but for
        // what the turns without a packet slowed it down.
        CHECK(played == 1100);
        CHECK(due - stalled < 100 * packetTime + packetTime / 2);
        CHECK(due - stalled >= 100 * packetTime);
    }
}

TEST_CASE("Packets that come in parts after a stall are played at once too") {
    // Ten turns find nothing. Four packets come, are played and the next turn
    // finds the ring as it should be; the other six come 8 ms later.
    PlayoutSchedule schedule(1, kSlots, std::chrono::nanoseconds(1'000'000));
    uint64_t newest = 0;
    for (int i = 0; i < 1000; ++i) schedule.next(++newest, 1);
    for (int i = 0; i < 10; ++i) schedule.next(newest, 1);
    newest += 4;
    const auto turn = [&] {
        while (schedule.next(newest, 1).untilNext.count() == 0) {}
        return newest + 1 - schedule.playing();
    };
    for (int i = 0; i < 8; ++i) {
        ++newest;
        CHECK(turn() == 0);
    }
    newest += 7;
    CHECK(turn() == 0);
}

TEST_CASE("After a stall long enough for a new run what waits is played at once too") {
    // 100 ms: SequenceTracker starts a new run then, and its cushion has to
    // fill. Sixty turns find nothing, and forty the first packet of the run.
    PlayoutSchedule schedule(kCushion, kSlots, std::chrono::nanoseconds(1'000'000));
    uint64_t newest = kCushion - 1;
    for (int i = 0; i < 1000; ++i) schedule.next(++newest, 1);
    for (uint64_t i = 0; i < kCushion + 60; ++i) schedule.next(newest, 1);
    const uint64_t run = ++newest;
    for (int i = 0; i < 40; ++i) schedule.next(newest, run);
    newest += 99;
    while (schedule.next(newest, run).untilNext.count() == 0) {}
    CHECK(newest + 1 - schedule.playing() <= kCushion);
}

TEST_CASE("Packets that come late long after a stall are left to the rate") {
    PlayoutSchedule schedule(1, kSlots, std::chrono::nanoseconds(1'000'000));
    uint64_t newest = 0;
    for (int i = 0; i < 1000; ++i) schedule.next(++newest, 1);
    for (int i = 0; i < 10; ++i) schedule.next(newest, 1);
    for (int i = 0; i < 101; ++i) schedule.next(++newest, 1);
    newest += 4;
    CHECK(schedule.next(newest, 1).untilNext.count() > 0);
}

TEST_CASE("Packets that are gone are not made good for by playing the others faster") {
    // The sender stood still and leaves out what it did not send.
    PlayoutSchedule schedule(1, kSlots, std::chrono::nanoseconds(1'000'000));
    uint64_t newest = 0;
    for (int i = 0; i < 10; ++i) schedule.next(++newest, 1);
    for (int i = 0; i < 50; ++i) schedule.next(newest, 1);
    for (int i = 0; i < 200; ++i) CHECK(schedule.next(++newest, 1).untilNext.count() > 0);
}

TEST_CASE("With one clock there is not a fault in ten minutes") {
    for (const int frames : {6, 48, 192}) {     // 125 us, 1 ms and 4 ms
        CAPTURE(frames);
        const Outcome outcome = play(frames, 0.0, 600.0);
        CHECK(outcome.shortReads == 0);
        CHECK(outcome.skips == 0);
        CHECK(outcome.dry == 0);
        CHECK(outcome.recoveries.empty());
        CHECK(outcome.fewest >= kCushion - 2);
        CHECK(outcome.most <= kCushion + 2);
    }
    for (const size_t block : {1024, 2048, 4096}) {
        CAPTURE(block);
        const Outcome outcome = play(48, 0.0, 600.0, 1.0, true, block);
        CHECK(outcome.shortReads == 0);
        CHECK(outcome.dropped == 0);
        CHECK(outcome.recoveries.empty());
    }
}

TEST_CASE("Turned round, the regulation runs away") {
    for (const int frames : {6, 48, 192}) {
        CAPTURE(frames);
        const Outcome outcome = play(frames, 0.0, 600.0, /*sign=*/-1.0);
        CHECK(outcome.dry + outcome.skips > 100);
    }
}

TEST_CASE("Nobody looking after the ring, a slow sender costs a gap every few seconds") {
    for (const int frames : {6, 48, 192}) {
        CAPTURE(frames);
        CHECK(play(frames, -100.0, 600.0, 1.0, /*guarded=*/false).shortReads > 12);
    }
}

TEST_CASE("Two clocks cost one recovery each time the drift crosses the ring") {
    // 100 ppm at 48 kHz is 4.8 samples a second, and nothing resamples. The
    // recovery puts (2048 - 512) / 2 frames on either side, less a packet for
    // when the ring is looked at and one for how the packets fall in a read.
    for (const double ppm : {-100.0, 100.0}) {
        for (const int frames : {6, 48, 192}) {
            CAPTURE(ppm);
            CAPTURE(frames);
            constexpr double kSeconds = 600.0;
            constexpr double kDrift = kRate * 100.0 * 1e-6;
            constexpr double kMargin = (kRoom - kBlock) / 2.0;
            const double least = (kMargin - 2.0 * frames) / kDrift;

            const Outcome outcome = play(frames, ppm, kSeconds);
            CHECK(outcome.skips == 0);
            CHECK(outcome.dry == 0);
            CHECK(outcome.fewest >= kCushion - 2);
            CHECK(outcome.most <= kCushion + 2);

            // It does come, and nothing goes wrong but that.
            REQUIRE_FALSE(outcome.recoveries.empty());
            CHECK(outcome.shortReads <= static_cast<int>(outcome.recoveries.size()));
            double last = 0.0;
            for (const double when : outcome.recoveries) {
                CHECK(when - last >= least);
                last = when;
            }
        }
    }
}

TEST_CASE("A larger ring is not more latency") {
    for (const size_t block : {64, 512, 1024, 2048}) {
        const double margin = static_cast<double>(std::max<size_t>(2048, 2 * block) - block) / 2.0;
        for (const double ppm : {-100.0, 100.0}) {
            CAPTURE(block);
            CAPTURE(ppm);
            const Outcome large = play(48, ppm, 1200.0, 1.0, true, block, 8192);
            const Outcome small = play(48, ppm, 1200.0, 1.0, true, block, 2048);
            REQUIRE_FALSE(large.recoveries.empty());

            // What a recovery aims at: half of what the room has over a read,
            // and not the middle of the ring.
            CHECK(std::abs(large.levelAfter - margin) <= 2 * 48 + 11 * 4.8);
            if (block <= 1024) {
                CHECK(large.levelBefore == doctest::Approx(small.levelBefore));
                CHECK(large.levelAfter == doctest::Approx(small.levelAfter));
                CHECK(large.recoveries == small.recoveries);
            }
        }
    }
}

TEST_CASE("A device that reads much at a time loses no more than one that reads little") {
    // The room is twice the read and 2048 at least, so what is to spare on
    // either side is half a read, and that is what a recovery leaves out.
    for (const size_t block : {1024, 2048, 4096}) {
        const size_t margin = (std::max<size_t>(2048, 2 * block) - block) / 2;
        for (const double ppm : {-100.0, 100.0}) {
            for (const int frames : {6, 48, 192}) {
                CAPTURE(block);
                CAPTURE(ppm);
                CAPTURE(frames);
                const size_t packet = static_cast<size_t>(frames);
                const double least = static_cast<double>(margin - 2 * packet) / (kRate * 1e-4);
                const Outcome outcome = play(frames, ppm, 1200.0, 1.0, true, block);
                REQUIRE_FALSE(outcome.recoveries.empty());
                CHECK(outcome.shortReads <= static_cast<int>(outcome.recoveries.size()));
                CHECK(outcome.dropped <= outcome.recoveries.size() * (margin + packet));
                for (size_t i = 1; i < outcome.recoveries.size(); ++i) {
                    CHECK(outcome.recoveries[i] - outcome.recoveries[i - 1] >= least);
                }
            }
        }
    }
}
