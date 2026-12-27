//
// TestPTPForeignMasterTable.cpp
// AES67 core
// Which of the masters heard on a segment is the best alive.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPForeignMasterTable.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>

using namespace AES67;
using namespace std::chrono_literals;

namespace {

const PTPForeignMasterTable::TimePoint kStart{};
constexpr int kMultiplier = 3;

PTPForeignMasterTable::TimePoint timeAt(std::chrono::nanoseconds at) {
    return kStart + std::chrono::duration_cast<std::chrono::steady_clock::duration>(at);
}

/// An Announce heard `at` after the start, from the port of clock `port`.
PTPAnnounceData announce(uint8_t port, uint8_t grandmaster, uint8_t priority1, uint8_t clockClass,
                         uint16_t steps, std::chrono::nanoseconds at = 0ns) {
    PTPAnnounceData data{};
    PTPPortIdentity source;
    source.clockIdentity.id[7] = port;
    source.portNumber = 1;
    data.setSourcePort(source);
    PTPClockIdentity identity;
    identity.id[7] = grandmaster;
    data.setGrandmasterId(identity);
    data.dataset.priority1 = priority1;
    data.dataset.clockClass = clockClass;
    data.dataset.stepsRemoved = steps;
    data.lastReceived = timeAt(at);
    return data;
}

void hear(PTPForeignMasterTable& table, const PTPAnnounceData& data,
          std::chrono::nanoseconds interval = 1s) {
    table.record(data, interval, kMultiplier);
}

/// The two Announces that make a port a master, both at the same moment.
void qualify(PTPForeignMasterTable& table, const PTPAnnounceData& data,
             std::chrono::nanoseconds interval = 1s) {
    hear(table, data, interval);
    hear(table, data, interval);
}

/// The port of the best master at `at`, 0 when there is none.
int bestAt(const PTPForeignMasterTable& table, std::chrono::nanoseconds at) {
    const auto best = table.best(timeAt(at));
    return best ? best->sourcePort().clockIdentity.id[7] : 0;
}

}  // namespace

TEST_CASE("An empty table has no best master") {
    CHECK(bestAt(PTPForeignMasterTable{}, 0ns) == 0);
}

TEST_CASE("A master is timed by what it announces, within bounds") {
    CHECK(announceIntervalOf(1, -5, 5, 7s) == 2s);
    CHECK(announceIntervalOf(-5, -5, 5, 7s) == 31250us);
    CHECK(announceIntervalOf(5, -5, 5, 7s) == 32s);
    CHECK(announceIntervalOf(-6, -5, 5, 7s) == 7s);
    CHECK(announceIntervalOf(6, -5, 5, 7s) == 7s);
    CHECK(announceIntervalOf(0x7F, -5, 5, 7s) == 7s);
}

TEST_CASE("One Announce is not a master, a second within four intervals is") {
    // sec 9.3.2.5, with the window of sec 9.3.2.4.4. The second one comes
    // after the receipt timeout of three and inside the window of four.
    PTPForeignMasterTable table;
    hear(table, announce(1, 1, 10, 6, 0));
    CHECK(bestAt(table, 0ns) == 0);
    hear(table, announce(1, 1, 10, 6, 0, 4s));
    CHECK(bestAt(table, 4s) == 1);

    PTPForeignMasterTable late;
    hear(late, announce(1, 1, 10, 6, 0));
    hear(late, announce(1, 1, 10, 6, 0, 4s + 1ns));
    CHECK(bestAt(late, 4s + 1ns) == 0);
    // Which makes that one the first of the next pair.
    hear(late, announce(1, 1, 10, 6, 0, 5s));
    CHECK(bestAt(late, 5s) == 1);
}

TEST_CASE("One forged Announce does not displace the master in use") {
    PTPForeignMasterTable table;
    qualify(table, announce(1, 1, 128, 6, 0));
    hear(table, announce(2, 2, 0, 6, 0), 32s);
    CHECK(bestAt(table, 1s) == 1);
    // Another master heard in between does not make it forget the first.
    hear(table, announce(1, 1, 128, 6, 0, 3s));
    hear(table, announce(2, 2, 0, 6, 0, 32s), 32s);
    CHECK(bestAt(table, 32s) == 2);
}

TEST_CASE("A master stays one while its own timeout holds") {
    // A multiplier longer than the window: five intervals of silence are
    // allowed here, and the Announce after them is not a first one.
    PTPForeignMasterTable table;
    table.record(announce(1, 1, 10, 6, 0), 1s, 10);
    table.record(announce(1, 1, 10, 6, 0), 1s, 10);
    table.record(announce(1, 1, 10, 6, 0, 5s), 1s, 10);
    CHECK(bestAt(table, 5s) == 1);

    // Past it, it is.
    table.record(announce(1, 1, 10, 6, 0, 16s), 1s, 10);
    CHECK(bestAt(table, 16s) == 0);
}

TEST_CASE("A port that changes its interval qualifies by the longer one") {
    PTPForeignMasterTable slower;
    hear(slower, announce(1, 1, 10, 6, 0), 125ms);
    hear(slower, announce(1, 1, 10, 6, 0, 2s), 2s);
    CHECK(bestAt(slower, 2s) == 1);

    PTPForeignMasterTable faster;
    hear(faster, announce(1, 1, 10, 6, 0), 2s);
    hear(faster, announce(1, 1, 10, 6, 0, 2s), 125ms);
    CHECK(bestAt(faster, 2s) == 1);

    // Whoever else is heard meanwhile: the four intervals of 125 ms are over
    // by then, and only the next Announce says that they are 2 s now.
    PTPForeignMasterTable shared;
    hear(shared, announce(1, 1, 10, 6, 0), 125ms);
    hear(shared, announce(2, 2, 20, 6, 0, 1s));
    hear(shared, announce(1, 1, 10, 6, 0, 2s), 2s);
    CHECK(bestAt(shared, 2s) == 1);
}

TEST_CASE("A path of 255 steps is never chosen, nor speaks for its grandmaster") {
    PTPForeignMasterTable table;
    qualify(table, announce(1, 1, 10, 6, 255));
    CHECK(bestAt(table, 0ns) == 0);
    qualify(table, announce(2, 2, 20, 6, 254));
    CHECK(bestAt(table, 0ns) == 2);
    // The one in use stops being usable with the Announce that says so.
    hear(table, announce(2, 2, 20, 6, 255, 1s));
    CHECK(bestAt(table, 1s) == 0);
}

TEST_CASE("The second Announce of a better port is waited for, and no longer") {
    const MasterDataset ours = announce(9, 9, 128, 248, 0).dataset;
    PTPForeignMasterTable table;
    CHECK_FALSE(table.expectsBetterThan(ours, timeAt(0ns)));

    // One interval and half of it.
    hear(table, announce(1, 1, 10, 6, 0), 2s);
    CHECK(table.expectsBetterThan(ours, timeAt(3s)));
    CHECK_FALSE(table.expectsBetterThan(ours, timeAt(3s + 1ns)));
    // Once it is a master there is nothing to wait for.
    hear(table, announce(1, 1, 10, 6, 0, 2s), 2s);
    CHECK_FALSE(table.expectsBetterThan(ours, timeAt(2s)));

    // The margin is never below 500 ms.
    PTPForeignMasterTable quick;
    hear(quick, announce(1, 1, 10, 6, 0), 125ms);
    CHECK(quick.expectsBetterThan(ours, timeAt(625ms)));
    CHECK_FALSE(quick.expectsBetterThan(ours, timeAt(625ms + 1ns)));

    // Neither a worse port nor one too far away is worth waiting for.
    PTPForeignMasterTable others;
    hear(others, announce(1, 1, 200, 6, 0));
    hear(others, announce(2, 2, 10, 6, 255));
    CHECK_FALSE(others.expectsBetterThan(ours, timeAt(0ns)));
}

TEST_CASE("When the best leaves the next best is known already") {
    PTPForeignMasterTable table;
    qualify(table, announce(1, 1, 10, 6, 0));
    qualify(table, announce(2, 2, 20, 6, 0, 2s));
    CHECK(bestAt(table, 3s) == 1);
    CHECK(bestAt(table, 3s + 1ns) == 2);
    CHECK(bestAt(table, 5s + 1ns) == 0);
}

TEST_CASE("Each master is timed by its own interval") {
    PTPForeignMasterTable table;
    qualify(table, announce(1, 1, 10, 6, 0), 4s);
    qualify(table, announce(2, 2, 5, 6, 0));
    CHECK(bestAt(table, 1s) == 2);
    CHECK(bestAt(table, 4s) == 1);
    CHECK(bestAt(table, 12s) == 1);
    CHECK(bestAt(table, 13s) == 0);
}

TEST_CASE("A port is known by its newest Announce, better or worse") {
    PTPForeignMasterTable table;
    qualify(table, announce(1, 1, 128, 6, 0));
    qualify(table, announce(2, 2, 128, 7, 0));
    CHECK(bestAt(table, 0ns) == 1);
    hear(table, announce(1, 1, 128, 248, 0, 1s));
    CHECK(table.size() == 2);
    CHECK(bestAt(table, 1s) == 2);
}

TEST_CASE("A stale relay does not speak for its grandmaster, in any order") {
    // Grandmaster 1 has dropped from class 6 to 187. Port 1 is a step away
    // and says so; port 3, three steps away, still relays class 6. Between
    // the two lies grandmaster 2 at class 7. Compared in pairs, 1 beats 3,
    // 3 beats 2 and 2 beats 1.
    std::array<PTPAnnounceData, 3> heard{announce(1, 1, 128, 187, 1), announce(2, 2, 128, 7, 0),
                                         announce(3, 1, 128, 6, 3)};
    std::array<size_t, 3> order{0, 1, 2};
    do {
        PTPForeignMasterTable table;
        for (const size_t i : order) qualify(table, heard[i]);
        CHECK(bestAt(table, 0ns) == 2);
    } while (std::next_permutation(order.begin(), order.end()));
}

TEST_CASE("Invented identities neither grow the table nor push out a master") {
    PTPForeignMasterTable table;
    qualify(table, announce(1, 1, 10, 6, 0));
    qualify(table, announce(2, 2, 20, 6, 0, 1s));
    for (uint8_t i = 3; i < 200; ++i) {
        hear(table, announce(i, i, 0, 6, 0, 1s + std::chrono::milliseconds(i)));
        CHECK(table.size() <= PTPForeignMasterTable::kMaxForeignMasters);
    }
    CHECK(bestAt(table, 2s) == 1);
    CHECK(bestAt(table, 3s + 1ns) == 2);
}

TEST_CASE("Masters that have left make room before anybody else") {
    // Fifteen that were masters and are silent since, and one heard once.
    PTPForeignMasterTable table;
    for (uint8_t i = 1; i < PTPForeignMasterTable::kMaxForeignMasters; ++i) {
        qualify(table, announce(i, i, 200, 6, 0));
    }
    hear(table, announce(100, 100, 10, 6, 0, 10s));
    hear(table, announce(101, 101, 20, 6, 0, 10s));
    CHECK(table.size() == PTPForeignMasterTable::kMaxForeignMasters);
    hear(table, announce(100, 100, 10, 6, 0, 11s));
    CHECK(bestAt(table, 11s) == 100);
}

TEST_CASE("A full table still lets a better master in") {
    PTPForeignMasterTable table;
    for (uint8_t i = 1; i <= PTPForeignMasterTable::kMaxForeignMasters; ++i) {
        qualify(table, announce(i, i, 200, 6, 0));
    }
    qualify(table, announce(100, 100, 10, 6, 0, 1s));
    CHECK(bestAt(table, 1s) == 100);
    CHECK(table.size() == PTPForeignMasterTable::kMaxForeignMasters);
}
