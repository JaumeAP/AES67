//
// TestSourceFilterSet.cpp
// AES67 macOS Driver
//
// Source filters (RFC 4570) applied to the address a packet came from. How a
// description carries them is the core's TestSourceFilter.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/SourceFilterSet.h"

#include <string>
#include <vector>

using namespace AES67;
using AES67::RTP::SourceFilterSet;

namespace {

/// The set a receiver of 239.69.83.171 makes of these filters.
SourceFilterSet setOf(const std::vector<std::string>& values) {
    std::vector<SDPSourceFilter> filters;
    for (const std::string& value : values) {
        const auto filter = SDPSourceFilter::parse(value);
        REQUIRE(filter);
        filters.push_back(*filter);
    }
    return {filters, "239.69.83.171"};
}

in_addr_t ip(const char* address) { return inet_addr(address); }

} // namespace

TEST_CASE("Without a filter everybody is taken") {
    SourceFilterSet none;
    CHECK(none.takes(ip("10.0.0.1")));
    CHECK(none.refused() == 0);
}

TEST_CASE("Incl takes those it lists, excl all but those") {
    SourceFilterSet included = setOf({"incl IN IP4 239.69.83.171 10.0.0.1 10.0.0.2"});
    CHECK(included.takes(ip("10.0.0.1")));
    CHECK(included.takes(ip("10.0.0.2")));
    CHECK_FALSE(included.takes(ip("10.0.0.3")));
    CHECK_FALSE(included.takes(ip("10.0.0.3")));
    CHECK(included.refused() == 2);

    SourceFilterSet excluded = setOf({"excl IN IP4 * 10.0.0.1"});
    CHECK_FALSE(excluded.takes(ip("10.0.0.1")));
    CHECK(excluded.takes(ip("10.0.0.2")));
    CHECK(excluded.refused() == 1);
}

TEST_CASE("Several filters hold together, and one for another destination does not count") {
    SourceFilterSet set = setOf({"incl IN IP4 239.69.83.171 10.0.0.1",
                                 "incl IN IP4 * 10.0.0.2",
                                 "excl IN IP4 239.69.83.171 10.0.0.2",
                                 "excl IN IP4 239.1.1.1 10.0.0.1"});
    CHECK(set.takes(ip("10.0.0.1")));
    CHECK_FALSE(set.takes(ip("10.0.0.2")));
    CHECK_FALSE(set.takes(ip("10.0.0.3")));
}

TEST_CASE("An incl entry of 0.0.0.0 names nobody") {
    // Earlier versions announced it for a sender that did not know its own
    // address. No packet comes from it.
    SourceFilterSet alone = setOf({"incl IN IP4 239.69.83.171 0.0.0.0"});
    CHECK(alone.takes(ip("10.0.0.1")));
    CHECK(alone.unreadable().empty());

    SourceFilterSet both = setOf({"incl IN IP4 239.69.83.171 0.0.0.0 10.0.0.1"});
    CHECK(both.takes(ip("10.0.0.1")));
    CHECK_FALSE(both.takes(ip("10.0.0.2")));
}

TEST_CASE("One incl entry that cannot be read switches every incl list off") {
    SourceFilterSet set = setOf({"incl IN IP4 239.69.83.171 10.0.0.1",
                                 "incl IN * 239.69.83.171 studio-a.example",
                                 "excl IN IP4 239.69.83.171 10.0.0.66"});
    CHECK_FALSE(set.includeReadable());
    CHECK(set.unreadable() == std::vector<std::string>{"studio-a.example"});
    CHECK(set.takes(ip("10.0.0.3")));           // it may be studio-a
    CHECK_FALSE(set.takes(ip("10.0.0.66")));    // this one was named to be kept out
}

TEST_CASE("An excl entry that cannot be read is reported, and the rest holds") {
    SourceFilterSet set = setOf({"incl IN IP4 239.69.83.171 10.0.0.1",
                                 "excl IN * 239.69.83.171 studio-b.example 10.0.0.66"});
    CHECK(set.includeReadable());
    CHECK(set.unreadable() == std::vector<std::string>{"studio-b.example"});
    CHECK(set.takes(ip("10.0.0.1")));
    CHECK_FALSE(set.takes(ip("10.0.0.3")));
}
