//
// TestSourceFilter.cpp
// AES67 Core
//
// a=source-filter (RFC 4570): read, written, moved with the stream it is
// about, and applied to the address a packet came from.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/SDPParser.h"
#include "NetworkEngine/RTP/SourceFilterSet.h"

#include <optional>
#include <string>
#include <vector>

using namespace AES67;
using AES67::RTP::SourceFilterSet;

namespace {

/// A complete description with these source-filter lines in it.
std::optional<SDPSession> parseWithFilters(const std::string& lines) {
    return SDPParser::parseString(
        "v=0\r\no=- 1 1 IN IP4 192.168.1.100\r\ns=Studio A\r\n"
        "c=IN IP4 239.69.83.171/32\r\nt=0 0\r\nm=audio 5004 RTP/AVP 97\r\n"
        "a=rtpmap:97 L24/48000/2\r\n" + lines);
}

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

// ============================================================================
// In the description
// ============================================================================

TEST_CASE("An excl source filter names nobody as the source") {
    // RFC 4570: excl lists who is not to be heard.
    const auto session = parseWithFilters("a=source-filter: excl IN IP4 239.69.83.171 192.168.1.66\r\n");
    REQUIRE(session);
    CHECK(session->sourceAddress.empty());

    // And it is written again as what it was.
    const std::string sdp = SDPParser::generate(*session);
    CHECK(sdp.find("a=source-filter: excl IN IP4 239.69.83.171 192.168.1.66\r\n") != std::string::npos);
    CHECK(sdp.find("incl") == std::string::npos);
}

TEST_CASE("An incl source filter keeps every address it lists, and in order") {
    const std::string line = "a=source-filter: incl IN IP4 239.69.83.171 10.0.0.1 10.0.0.2 10.0.0.3\r\n";
    const auto session = parseWithFilters(line);
    REQUIRE(session);
    CHECK(session->sourceAddress == "10.0.0.1");
    REQUIRE(session->sourceFilters.size() == 1);
    CHECK_FALSE(session->sourceFilters[0].exclude);
    CHECK(session->sourceFilters[0].sources ==
          std::vector<std::string>{"10.0.0.1", "10.0.0.2", "10.0.0.3"});

    // Once, not once more for sourceAddress.
    const std::string sdp = SDPParser::generate(*session);
    CHECK(sdp.find(line) != std::string::npos);
    CHECK(sdp.find("source-filter") == sdp.rfind("source-filter"));
}

TEST_CASE("A source filter is about one destination") {
    auto session = parseWithFilters("a=source-filter: incl IN IP4 239.69.83.171 10.0.0.1\r\n");
    REQUIRE(session);
    CHECK(session->sourceFilters[0].appliesTo("239.69.83.171"));
    CHECK_FALSE(session->sourceFilters[0].appliesTo("239.69.83.172"));

    const auto any = SDPSourceFilter::parse("excl IN IP4 * 10.0.0.1");
    REQUIRE(any);
    CHECK(any->appliesTo("239.69.83.172"));

    // A filter for some other destination names no source for this one.
    session->connectionAddress = "239.69.83.172";
    const std::string sdp = SDPParser::generate(*session);
    CHECK(sdp.find("a=source-filter: incl IN IP4 239.69.83.172 10.0.0.1\r\n") != std::string::npos);
    CHECK(sdp.find("source-filter") == sdp.rfind("source-filter"));
}

TEST_CASE("Moving a stream takes its filters along, whole") {
    auto session = parseWithFilters("a=source-filter: incl IN IP4 239.69.83.171 10.0.0.1 10.0.0.2\r\n"
                                    "a=source-filter: excl IN IP4 239.69.83.171 10.0.0.66\r\n"
                                    "a=source-filter: excl IN IP4 * 10.0.0.67\r\n"
                                    "a=source-filter: incl IN IP4 239.1.1.1 10.0.0.9\r\n");
    REQUIRE(session);
    session->setDestination("239.69.83.172");
    CHECK(session->connectionAddress == "239.69.83.172");

    std::vector<std::string> filters;
    for (const SDPSourceFilter& filter : session->sourceFilters) filters.push_back(filter.toString());
    CHECK(filters == std::vector<std::string>{
        "incl IN IP4 239.69.83.172 10.0.0.1 10.0.0.2",
        "excl IN IP4 239.69.83.172 10.0.0.66",
        "excl IN IP4 * 10.0.0.67",              // about every destination already
        "incl IN IP4 239.1.1.1 10.0.0.9"});     // never was about this one
}

TEST_CASE("Only an a=source-filter line makes a filter") {
    // sourceAddress has other origins, and a receiver filters by the list.
    SDPSession own = SDPParser::createDefaultTxSession(
        "Studio A", "192.168.1.100", "239.69.83.171", 5004, 2, 48000);
    CHECK(own.sourceFilters.empty());

    own.sourceAddress.clear();
    SDPParser::nameOwnSource(own);
    CHECK_FALSE(own.sourceAddress.empty());
    CHECK(own.sourceFilters.empty());

    CHECK(SDPParser::fromStreamInfo(SDPParser::toStreamInfo(own)).sourceFilters.empty());
}

TEST_CASE("A source filter with a part missing is refused") {
    CHECK_FALSE(SDPSourceFilter::parse(""));
    CHECK_FALSE(SDPSourceFilter::parse("incl IN IP4 239.69.83.171"));
    CHECK_FALSE(SDPSourceFilter::parse("only IN IP4 239.69.83.171 10.0.0.1"));
    CHECK(SDPSourceFilter::parse(" incl IN IP4 239.69.83.171  10.0.0.1 ")->toString() ==
          "incl IN IP4 239.69.83.171 10.0.0.1");
}

// ============================================================================
// On a packet's address
// ============================================================================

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
