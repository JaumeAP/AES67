//
// TestPlayoutCursor.cpp
// AES67 Core
//
// The playing side of the receiver, one packet time after another.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/PlayoutCursor.h"

using AES67::RTP::PlayoutCursor;
using Action = PlayoutCursor::Action;

namespace {

/// Checks that the next step plays this position, with nothing skipped.
void plays(PlayoutCursor& cursor, uint64_t newest, uint64_t runStart, uint64_t position) {
    const PlayoutCursor::Step step = cursor.next(newest, runStart);
    CHECK(step.action == Action::Play);
    CHECK(step.position == position);
    CHECK_FALSE(step.skipped);
    CHECK(cursor.playing() == position + 1);
}

} // namespace

TEST_CASE("Nothing is played before the cushion is there, then one after another") {
    PlayoutCursor cursor(3, 32);
    CHECK(cursor.next(0, 0).action == Action::Wait);
    CHECK(cursor.next(1, 1).action == Action::Wait);
    CHECK(cursor.next(2, 1).action == Action::Wait);
    CHECK(cursor.playing() == 1);
    plays(cursor, 3, 1, 1);
    // The cushion is asked for once a run and not kept up afterwards.
    plays(cursor, 3, 1, 2);
    plays(cursor, 3, 1, 3);
}

TEST_CASE("An underrun stays where it is, and goes on without a new cushion") {
    PlayoutCursor cursor(2, 32);
    plays(cursor, 2, 1, 1);
    plays(cursor, 2, 1, 2);
    CHECK(cursor.next(2, 1).action == Action::Underrun);
    CHECK(cursor.next(2, 1).action == Action::Underrun);
    CHECK(cursor.playing() == 3);
    // 3 was lost, and 4 shows it: 3 is played, as silence, exactly once.
    plays(cursor, 4, 1, 3);
    plays(cursor, 4, 1, 4);
}

TEST_CASE("A new run is played after the old one and waits for its own cushion") {
    PlayoutCursor cursor(3, 32);
    plays(cursor, 4, 1, 1);
    // The new run began at 5: what is left of the old one goes first.
    plays(cursor, 5, 5, 2);
    plays(cursor, 5, 5, 3);
    plays(cursor, 5, 5, 4);
    CHECK(cursor.next(5, 5).action == Action::Wait);
    CHECK(cursor.next(6, 5).action == Action::Wait);
    plays(cursor, 7, 5, 5);
}

TEST_CASE("A player further behind than the buffer holds steps up to the cushion") {
    PlayoutCursor cursor(3, 32);
    plays(cursor, 3, 1, 1);

    SUBCASE("a full buffer is not further behind") {
        plays(cursor, 2 + 31, 1, 2);
    }
    SUBCASE("one more is") {
        const PlayoutCursor::Step step = cursor.next(2 + 32, 1);
        CHECK(step.skipped);
        CHECK(step.action == Action::Play);
        CHECK(step.position == 34 - 2);         // 32, 33 and 34 are the cushion
        plays(cursor, 34, 1, 33);               // reported once
    }
    SUBCASE("into a run that had not begun to play") {
        const PlayoutCursor::Step step = cursor.next(2 + 32, 33);
        CHECK(step.skipped);
        CHECK(step.position == 32);
        CHECK(cursor.next(34, 33).action == Action::Wait);
        plays(cursor, 35, 33, 33);
    }
}

TEST_CASE("A cushion as deep as the buffer still opens") {
    PlayoutCursor cursor(32, 32);
    CHECK(cursor.next(31, 1).action == Action::Wait);
    plays(cursor, 32, 1, 1);
}

TEST_CASE("A cushion of nothing is one packet") {
    PlayoutCursor cursor(0, 32);
    CHECK(cursor.next(0, 0).action == Action::Wait);
    plays(cursor, 1, 1, 1);
}
