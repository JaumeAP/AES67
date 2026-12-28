//
// TestNetworkInterfaces.cpp
// AES67 RAVENNA session layer
// The hardware addresses of whatever interfaces this machine has.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Ravenna/NetworkInterfaces.h"

#include <net/if.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

using namespace AES67::Ravenna;

namespace {

std::vector<std::string> interfaceNames() {
    std::vector<std::string> names;
    struct if_nameindex* all = ::if_nameindex();
    if (all == nullptr) return names;
    for (const struct if_nameindex* each = all; each->if_index != 0; ++each) {
        names.emplace_back(each->if_name);
    }
    ::if_freenameindex(all);
    return names;
}

}  // namespace

TEST_CASE("No interface is given an address that every machine has") {
    const std::array<uint8_t, 6> zero{};
    const std::array<uint8_t, 6> placeholder{0x02, 0, 0, 0, 0, 0};
    const std::vector<std::string> names = interfaceNames();
    REQUIRE_FALSE(names.empty());
    for (const std::string& name : names) {
        CAPTURE(name);
        const auto address = hardwareAddressOf(name);
        CHECK(address != zero);
        CHECK(address != placeholder);

        // The text of it is the same address, and there is none without one.
        const auto text = macAddressOf(name);
        REQUIRE(text.has_value() == address.has_value());
        if (!address) continue;
        CHECK(text->size() == 17);
        unsigned first = 0;
        unsigned last = 0;
        REQUIRE(std::sscanf(text->c_str(), "%2x-%*2x-%*2x-%*2x-%*2x-%2x", &first, &last) == 2);
        CHECK(first == address->front());
        CHECK(last == address->back());
    }
}

TEST_CASE("A loopback and an interface that is not there have no address") {
#ifdef __APPLE__
    CHECK_FALSE(hardwareAddressOf("lo0").has_value());
#else
    CHECK_FALSE(hardwareAddressOf("lo").has_value());
#endif
    CHECK_FALSE(hardwareAddressOf("nosuch9").has_value());
    CHECK_FALSE(macAddressOf("nosuch9").has_value());
}

#ifdef __APPLE__
TEST_CASE("A Mac's own port has its address, whatever getifaddrs() says") {
    // en0 is the first port of every Mac, virtual ones included. On macOS 27
    // getifaddrs() has only the placeholder for it.
    if (::if_nametoindex("en0") == 0) return;
    CHECK(hardwareAddressOf("en0").has_value());
}
#endif
