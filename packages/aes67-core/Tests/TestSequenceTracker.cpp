//
// TestSequenceTracker.cpp
// AES67 Core
//
// RFC 3550's rules for sequence numbers (appendix A.1) and for a second source
// (sec 8.2), one packet at a time and with the clock in the test's hand.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/SequenceTracker.h"

using AES67::RTP::SequenceTracker;
using Verdict = SequenceTracker::Verdict;

namespace {

constexpr int64_t kMs = 1'000'000;

/// A tracker with a cushion of six, a player that keeps up to six packets
/// behind, and a millisecond of 48 samples between packets.
struct Stream {
    SequenceTracker tracker{6, 48};
    int64_t now{5'000'000'000};
    uint64_t playing{1};
    uint32_t epoch{0};      ///< what the sender's timestamps start from

    SequenceTracker::Result receive(uint16_t sequence, uint32_t ssrc = 7) {
        now += kMs;
        const auto result = tracker.track(ssrc, sequence, epoch + sequence * 48u, now, playing);
        if (tracker.newest() > 6) playing = tracker.newest() - 5;
        return result;
    }
    void receiveRun(uint16_t first, int count) {
        for (int i = 0; i < count; ++i) receive(static_cast<uint16_t>(first + i));
    }
};

} // namespace

TEST_CASE("Positions count up from one, whatever the sequence starts at") {
    Stream stream;
    const auto first = stream.receive(65534);
    CHECK(first.verdict == Verdict::Restart);
    CHECK(first.position == 1);

    for (uint64_t position = 2; position < 6; ++position) {     // across the wrap
        const auto next = stream.receive(static_cast<uint16_t>(65533 + position));
        CHECK(next.verdict == Verdict::Play);
        CHECK(next.position == position);
        CHECK(next.lost == 0);
    }
}

TEST_CASE("A gap the cushion can bridge keeps its places, a longer one starts a new run") {
    Stream stream;
    stream.receiveRun(100, 20);

    const auto bridged = stream.receive(126);       // 120..125 lost, six
    CHECK(bridged.verdict == Verdict::Play);
    CHECK(bridged.lost == 6);
    CHECK(bridged.position == 27);

    const auto jumped = stream.receive(134);        // 127..133 lost, seven
    CHECK(jumped.verdict == Verdict::Restart);
    CHECK(jumped.lost == 7);
    CHECK(jumped.position == 28);                   // right after the old run
}

TEST_CASE("The edge of RFC 3550's MAX_DROPOUT") {
    Stream stream;
    stream.receiveRun(0, 10);                       // newest 9

    SUBCASE("one short of it restarts at once") {
        CHECK(stream.receive(9 + 2999).verdict == Verdict::Restart);
    }
    SUBCASE("at it, the second packet in a row does") {
        CHECK(stream.receive(9 + 3000).verdict == Verdict::Suspect);
        const auto second = stream.receive(9 + 3001);
        CHECK(second.verdict == Verdict::Restart);
        CHECK(second.lost == 0);
        CHECK(second.position == 11);
    }
    SUBCASE("two that do not follow each other do not") {
        CHECK(stream.receive(20000).verdict == Verdict::Suspect);
        CHECK(stream.receive(30000).verdict == Verdict::Suspect);
        CHECK(stream.receive(10).verdict == Verdict::Play);
    }
    SUBCASE("nor two with a good one between them") {
        CHECK(stream.receive(20000).verdict == Verdict::Suspect);
        CHECK(stream.receive(10).verdict == Verdict::Play);
        CHECK(stream.receive(20001).verdict == Verdict::Suspect);
    }
}

TEST_CASE("A step back restarts on the second packet, far or near") {
    Stream stream;
    stream.receiveRun(5000, 60);                    // newest 5059

    uint16_t back = 0;
    SUBCASE("far") { back = 10; }
    SUBCASE("at RFC 3550's MAX_MISORDER") { back = 5059 - 100; }
    // Nearer still there is nothing to restart: a handful of packets are
    // duplicates and the run goes on.
    SUBCASE("inside it, but later than the cushion") { back = 5059 - 8; }

    stream.epoch = 1'000'000;                       // it starts over: a new time
    CHECK(stream.receive(back).verdict == Verdict::Suspect);
    CHECK(stream.receive(static_cast<uint16_t>(back + 1)).verdict == Verdict::Restart);
}

TEST_CASE("Late packets in a row, as old as their timestamps say, restart nothing") {
    Stream stream;
    stream.receiveRun(50, 51);                      // newest 100 at 51

    uint16_t first = 0;
    SUBCASE("just past the cushion") { first = 100 - 8; }
    SUBCASE("at the last step back that can be late") { first = 100 - 99; }

    for (uint16_t late = first; late < first + 2; ++late) {
        const auto result = stream.receive(late);
        CHECK(result.verdict == Verdict::Late);
        CHECK(result.outOfOrder);
        CHECK(result.lost == 0);
    }
    const auto next = stream.receive(101);
    CHECK(next.verdict == Verdict::Play);
    CHECK(next.position == 52);
    CHECK(next.lost == 0);
}

TEST_CASE("Late packets go to their place while it is still open") {
    Stream stream;
    stream.receiveRun(100, 20);                     // newest 119 at 20
    stream.receive(122);                            // 120, 121 missing; at 23

    const auto late = stream.receive(120);
    CHECK(late.verdict == Verdict::Play);
    CHECK(late.position == 21);
    CHECK(late.outOfOrder);

    stream.playing = 23;                            // both places played by now
    const auto tooLate = stream.receive(121);
    CHECK(tooLate.verdict == Verdict::Late);
    CHECK(tooLate.outOfOrder);

    CHECK(stream.receive(122).verdict == Verdict::Late);    // a duplicate
    CHECK(stream.receive(123).position == 24);              // undisturbed
}

TEST_CASE("A late packet cannot reach back across a restart") {
    // 499 would be the position before the new run's first, which belongs to
    // the old one.
    Stream stream;
    stream.receiveRun(100, 20);
    CHECK(stream.receive(500).verdict == Verdict::Restart);
    stream.playing = 1;
    CHECK(stream.receive(499).verdict == Verdict::Late);
}

TEST_CASE("Another SSRC waits until the current one has said nothing for 100 ms") {
    Stream stream;
    stream.receiveRun(100, 20);

    stream.now += 98 * kMs;
    CHECK(stream.receive(9000, 8).verdict == Verdict::OtherSource);     // 99 ms
    const auto taken = stream.receive(9001, 8);                         // 100 ms
    CHECK(taken.verdict == Verdict::Restart);
    CHECK(taken.position == 21);

    // And now the first is the stranger.
    CHECK(stream.receive(120, 7).verdict == Verdict::OtherSource);
    CHECK(stream.receive(9002, 8).verdict == Verdict::Play);
}

TEST_CASE("A stream that stopped long enough to be played out gets a new cushion") {
    Stream stream;
    stream.receiveRun(100, 20);

    stream.now += 200 * kMs;
    SUBCASE("played out: a new run") {
        stream.playing = 21;
        CHECK(stream.receive(120).verdict == Verdict::Restart);
    }
    SUBCASE("still something to play: the same one") {
        CHECK(stream.receive(120).verdict == Verdict::Play);
    }
}
