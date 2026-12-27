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
    data.lastReceived = kStart + std::chrono::duration_cast<
                                     std::chrono::steady_clock::duration>(at);
    return data;
}

/// The port of the best master at `at`, 0 when there is none.
int bestAt(const PTPForeignMasterTable& table, std::chrono::nanoseconds at) {
    const auto best = table.best(kStart + std::chrono::duration_cast<
                                              std::chrono::steady_clock::duration>(at));
    return best ? best->sourcePort().clockIdentity.id[7] : 0;
}

}  // namespace

TEST_CASE("An empty table has no best master") {
    CHECK(bestAt(PTPForeignMasterTable{}, 0ns) == 0);
}

TEST_CASE("When the best leaves the next best is known already") {
    PTPForeignMasterTable table;
    table.record(announce(1, 1, 10, 6, 0), 3s);
    table.record(announce(2, 2, 20, 6, 0, 2s), 3s);
    CHECK(bestAt(table, 3s) == 1);
    CHECK(bestAt(table, 3s + 1ns) == 2);
    CHECK(bestAt(table, 5s + 1ns) == 0);
}

TEST_CASE("Each master is timed by its own interval") {
    PTPForeignMasterTable table;
    table.record(announce(1, 1, 10, 6, 0), 12s);
    table.record(announce(2, 2, 5, 6, 0), 3s);
    CHECK(bestAt(table, 1s) == 2);
    CHECK(bestAt(table, 4s) == 1);
    CHECK(bestAt(table, 12s) == 1);
    CHECK(bestAt(table, 13s) == 0);
}

TEST_CASE("A port is known by its newest Announce, better or worse") {
    PTPForeignMasterTable table;
    table.record(announce(1, 1, 128, 6, 0), 3s);
    table.record(announce(2, 2, 128, 7, 0), 3s);
    CHECK(bestAt(table, 0ns) == 1);
    table.record(announce(1, 1, 128, 248, 0, 1s), 3s);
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
        for (const size_t i : order) table.record(heard[i], 3s);
        CHECK(bestAt(table, 0ns) == 2);
    } while (std::next_permutation(order.begin(), order.end()));
}

TEST_CASE("Invented identities neither grow the table nor push out the best") {
    PTPForeignMasterTable table;
    table.record(announce(1, 1, 10, 6, 0), 3s);
    for (uint8_t i = 2; i < 200; ++i) {
        table.record(announce(i, i, 200, 6, 0, std::chrono::milliseconds(i)), 3s);
        CHECK(table.size() <= PTPForeignMasterTable::kMaxForeignMasters);
    }
    CHECK(bestAt(table, 1s) == 1);
}
