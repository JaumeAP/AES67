//
// TestPTPLockedOffset.cpp
// AES67 Core
//
// An offset is never read under a lock that was not for it.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPLockedOffset.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <optional>
#include <thread>

using AES67::PTPLockedOffset;

TEST_CASE("The offset is there to show at any time and to use when it is locked") {
    PTPLockedOffset offset;
    CHECK_FALSE(offset.locked());
    CHECK_FALSE(offset.lockedOffsetNs().has_value());
    CHECK_FALSE(offset.read().deviationNs.has_value());

    offset.publish(-37'000'000'000, std::nullopt, false);
    CHECK(offset.offsetNs() == -37'000'000'000);
    CHECK_FALSE(offset.lockedOffsetNs().has_value());

    // A deviation of zero is one that is known.
    offset.publish(-37'000'000'001, 0, true);
    CHECK(offset.lockedOffsetNs() == -37'000'000'001);
    PTPLockedOffset::Reading reading = offset.read();
    CHECK(reading.offsetNs == -37'000'000'001);
    CHECK(reading.deviationNs == 0);
    CHECK(reading.locked);
    CHECK_FALSE(reading.inDoubt);

    // In doubt it is as locked as before, and nothing to correct a time by.
    offset.publish(-37'000'000'001, 0, true, true);
    CHECK(offset.locked());
    CHECK_FALSE(offset.lockedOffsetNs().has_value());
    reading = offset.read();
    CHECK(reading.offsetNs == -37'000'000'001);
    CHECK(reading.locked);
    CHECK(reading.inDoubt);
    offset.publish(-37'000'000'002, 0, true);
    CHECK(offset.lockedOffsetNs() == -37'000'000'002);

    // Without a lock there is nothing to doubt.
    offset.publish(5, 0, false, true);
    CHECK_FALSE(offset.locked());
    CHECK_FALSE(offset.read().inDoubt);

    offset.clear();
    CHECK(offset.offsetNs() == 0);
    CHECK_FALSE(offset.locked());
    CHECK_FALSE(offset.read().deviationNs.has_value());
}

TEST_CASE("Nobody reads as locked an offset that never was") {
    // Two clocks a year apart, each locked to in turn, and between them an
    // offset that is in doubt and one that is not locked.
    constexpr int64_t kOne = 5;
    constexpr int64_t kOther = 31'536'000'000'000'000;
    constexpr int64_t kDoubtful = -2;
    constexpr int64_t kNever = -1;
    PTPLockedOffset offset;
    std::atomic<bool> done{false};
    std::atomic<int> wrong{0};
    std::atomic<bool> read{false};
    std::array<std::thread, 3> readers;
    for (std::thread& reader : readers) {
        reader = std::thread([&] {
            while (!done.load()) {
                const auto all = offset.read();
                if (all.locked && all.offsetNs == kNever) ++wrong;
                if (all.locked && !all.inDoubt && all.offsetNs == kDoubtful) ++wrong;
                const auto got = offset.lockedOffsetNs();
                if (!got) continue;
                read = true;
                if (*got == kNever || *got == kDoubtful) ++wrong;
            }
        });
    }
    for (int i = 0; i < 3000000 || !read.load(); ++i) {
        offset.publish(i % 2 == 0 ? kOne : kOther, 0, true);
        offset.publish(kDoubtful, 0, true, true);
        offset.publish(kNever, std::nullopt, false);
    }
    done = true;
    for (std::thread& reader : readers) reader.join();
    CHECK(wrong.load() == 0);
}
