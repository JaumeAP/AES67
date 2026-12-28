// Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.
//
// TestOwnClockIdentity.cpp
// The clock identity this host gives its PTP ports, with and without a MAC to
// make it from. Nothing here opens a socket: TestPTPLoopback has the ports
// themselves use it.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/OwnClockIdentity.h"

#include "Ravenna/NetworkInterfaces.h"

#include <net/if.h>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#ifdef __APPLE__
#include <ctime>
#include <unistd.h>
#endif

using namespace AES67;

TEST_CASE("An interface's identity is made from its own address or from none") {
    // What EUI-48 to EUI-64 makes of 02:00:00:00:00:00 and of all zero.
    PTPClockIdentity ofPlaceholder;
    ofPlaceholder.id = {0x02, 0, 0, 0xFF, 0xFE, 0, 0, 0};
    PTPClockIdentity ofZero;
    ofZero.id = {0, 0, 0, 0xFF, 0xFE, 0, 0, 0};

    struct if_nameindex* all = ::if_nameindex();
    REQUIRE(all != nullptr);
    std::vector<std::string> names;
    for (const struct if_nameindex* each = all; each->if_index != 0; ++each) {
        names.emplace_back(each->if_name);
    }
    ::if_freenameindex(all);
    for (const std::string& name : names) {
        CAPTURE(name);
        const auto identity = clockIdentityOfInterface(name);
        CHECK(identity.has_value() == Ravenna::hardwareAddressOf(name).has_value());
        if (!identity) continue;
        CHECK(*identity != ofPlaceholder);
        CHECK(*identity != ofZero);
    }
    CHECK_FALSE(clockIdentityOfInterface("nosuch9").has_value());
}

TEST_CASE("The host's own identity is local and the same for every port") {
    const PTPClockIdentity identity = clockIdentityOfHost();
    // Bit 1 of the first octet: locally administered. Bit 0: a group.
    CHECK((identity.id[0] & 0x03) == 0x02);
    CHECK(clockIdentityOfHost() == identity);
}

#ifdef __APPLE__
TEST_CASE("Another process of this Mac, or the next run, has the same identity") {
    // It is a function of the UUID the system keeps and of nothing else.
    std::array<uint8_t, 16> uuid{};
    const struct timespec wait = {1, 0};
    REQUIRE(gethostuuid(uuid.data(), &wait) == 0);
    CHECK(clockIdentityOfHost() == PTPClockIdentity::fromHostId(uuid));
}
#endif
