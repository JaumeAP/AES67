//
// TestPTPServiceVersion.cpp
// AES67 macOS Driver
//
// Whether the version of the daemon's protocol came with a later one of the
// driver. Two numbers and a table: a suite of its own because the rest of
// TestPTPService waits by the clock, and the gate leaves that one out.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Shared/PTPServiceProtocol.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>

using namespace AES67;

TEST_CASE("Another version of the protocol comes with a later one of the driver") {
    // The driver that each version of the protocol came with. A version added
    // here is one that VERSION.txt has reached, and later than the last.
    struct Pair {
        uint32_t protocol;
        std::array<int, 4> driver;  // major, minor, patch, build
    };
    constexpr std::array<Pair, 2> kPairs{{{1, {0, 1, 3, 1}}, {2, {0, 1, 3, 2}}}};
    for (size_t i = 1; i < kPairs.size(); ++i) {
        CHECK(kPairs[i].protocol == kPairs[i - 1].protocol + 1);
        CHECK(kPairs[i].driver > kPairs[i - 1].driver);
    }
    CHECK(kPairs.back().protocol == kPTPServiceVersion);

    std::array<int, 4> now{};
    REQUIRE(std::sscanf(AES67_DRIVER_VERSION, "%d.%d.%d-build.%d",
                        &now[0], &now[1], &now[2], &now[3]) == 4);
    CHECK(now >= kPairs.back().driver);
}
