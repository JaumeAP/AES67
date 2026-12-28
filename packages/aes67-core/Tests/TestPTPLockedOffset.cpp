//
// TestPTPLockedOffset.cpp
// AES67 Core
//
// What a locked offset says, one thread at a time. That it is never read under
// a lock that was not for it is in TestPTPLockedOffsetTiming.cpp.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPLockedOffset.h"

#include <cstdint>
#include <optional>

using AES67::PTPLockedOffset;

TEST_CASE("The offset is there to show at any time and to use when it is locked") {
    PTPLockedOffset offset;
    CHECK_FALSE(offset.locked());
    CHECK_FALSE(offset.lockedOffsetNs().has_value());
    CHECK_FALSE(offset.read().deviationNs.has_value());

    offset.publish({-37'000'000'000, std::nullopt, false, false});
    CHECK(offset.offsetNs() == -37'000'000'000);
    CHECK_FALSE(offset.lockedOffsetNs().has_value());

    // A deviation of zero is one that is known.
    offset.publish({-37'000'000'001, 0, true, false});
    CHECK(offset.lockedOffsetNs() == -37'000'000'001);
    PTPLockedOffset::Reading reading = offset.read();
    CHECK(reading.offsetNs == -37'000'000'001);
    CHECK(reading.deviationNs == 0);
    CHECK(reading.locked);
    CHECK_FALSE(reading.inDoubt);

    // In doubt it is as locked as before, and nothing to correct a time by.
    offset.publish({-37'000'000'001, 0, true, true});
    CHECK(offset.locked());
    CHECK_FALSE(offset.lockedOffsetNs().has_value());
    reading = offset.read();
    CHECK(reading.offsetNs == -37'000'000'001);
    CHECK(reading.locked);
    CHECK(reading.inDoubt);
    offset.publish({-37'000'000'002, 0, true, false});
    CHECK(offset.lockedOffsetNs() == -37'000'000'002);

    // Without a lock there is nothing to doubt.
    offset.publish({5, 0, false, true});
    CHECK_FALSE(offset.locked());
    CHECK_FALSE(offset.read().inDoubt);

    offset.clear();
    CHECK(offset.offsetNs() == 0);
    CHECK_FALSE(offset.locked());
    CHECK_FALSE(offset.read().deviationNs.has_value());
}
