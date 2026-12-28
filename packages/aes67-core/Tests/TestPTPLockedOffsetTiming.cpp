//
// TestPTPLockedOffsetTiming.cpp
// AES67 Core
//
// An offset is never read under a lock that was not for it, with one thread
// writing and three reading.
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
        offset.publish({i % 2 == 0 ? kOne : kOther, 0, true, false});
        offset.publish({kDoubtful, 0, true, true});
        offset.publish({kNever, std::nullopt, false, false});
    }
    done = true;
    for (std::thread& reader : readers) reader.join();
    CHECK(wrong.load() == 0);
}
