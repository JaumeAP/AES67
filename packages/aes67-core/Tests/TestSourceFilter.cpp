//
// TestSourceFilter.cpp
// AES67 Core
//
// a=source-filter (RFC 4570): read, written, and moved with the stream it is
// about. Applying it to a packet's address takes a socket header, so that and
// its suite, TestSourceFilterSet, belong to the driver.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/SDPParser.h"

#include <optional>
#include <string>
#include <vector>

using namespace AES67;

namespace {

/// A complete description with these source-filter lines in it.
std::optional<SDPSession> parseWithFilters(const std::string& lines) {
    return SDPParser::parseString(
        "v=0\r\no=- 1 1 IN IP4 192.168.1.100\r\ns=Studio A\r\n"
        "c=IN IP4 239.69.83.171/32\r\nt=0 0\r\nm=audio 5004 RTP/AVP 97\r\n"
        "a=rtpmap:97 L24/48000/2\r\n" + lines);
}

} // namespace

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

TEST_CASE("The source is named by a filter about this stream's address") {
    const std::string own = "a=source-filter: incl IN IP4 239.69.83.171 10.0.0.1\r\n";
    const std::string other = "a=source-filter: incl IN IP4 239.69.83.172 10.0.0.2\r\n";
    for (const std::string& lines : {own + other, other + own}) {
        CAPTURE(lines);
        const auto session = parseWithFilters(lines);
        REQUIRE(session);
        CHECK(session->sourceAddress == "10.0.0.1");
        CHECK(session->sourceFilters.size() == 2);
    }
    CHECK(parseWithFilters(other)->sourceAddress.empty());
    CHECK(parseWithFilters("a=source-filter: incl IN IP4 * 10.0.0.3\r\n")->sourceAddress == "10.0.0.3");

    // Said for the whole session, before the media says its address.
    const auto early = SDPParser::parseString(
        "v=0\r\no=- 1 1 IN IP4 192.168.1.100\r\ns=Studio A\r\nt=0 0\r\n" + own +
        "m=audio 5004 RTP/AVP 97\r\nc=IN IP4 239.69.83.171/32\r\na=rtpmap:97 L24/48000/2\r\n");
    REQUIRE(early);
    CHECK(early->sourceAddress == "10.0.0.1");
}

TEST_CASE("The media's source filters stand instead of the session's") {
    // RFC 4570 sec 3.1: a source-filter at the media level overrides any at
    // the session level. Two of the media's own hold together.
    const auto parse = [](const std::string& media) {
        return SDPParser::parseString(
            "v=0\r\no=- 1 1 IN IP4 192.168.1.100\r\ns=Studio A\r\nt=0 0\r\n"
            "a=source-filter: incl IN IP4 * 10.0.0.1\r\n"
            "a=source-filter: excl IN IP4 * 10.0.0.2\r\n"
            "m=audio 5004 RTP/AVP 97\r\nc=IN IP4 239.69.83.171/32\r\n"
            "a=rtpmap:97 L24/48000/2\r\n" + media);
    };
    const auto inherited = parse("");
    REQUIRE(inherited);
    CHECK(inherited->sourceFilters.size() == 2);
    CHECK(inherited->sourceAddress == "10.0.0.1");

    const auto overridden = parse("a=source-filter: excl IN IP4 * 10.0.0.3\r\n"
                                  "a=source-filter: excl IN IP4 * 10.0.0.4\r\n");
    REQUIRE(overridden);
    REQUIRE(overridden->sourceFilters.size() == 2);
    CHECK(overridden->sourceFilters[0].sources.front() == "10.0.0.3");
    CHECK(overridden->sourceFilters[1].sources.front() == "10.0.0.4");
    CHECK(overridden->sourceAddress.empty());
}

TEST_CASE("0.0.0.0 in an incl filter is not the source") {
    // Written by a sender that did not know its own address.
    CHECK(parseWithFilters("a=source-filter: incl IN IP4 * 0.0.0.0\r\n")->sourceAddress.empty());
    CHECK(parseWithFilters("a=source-filter: incl IN IP4 * 0.0.0.0 10.0.0.1\r\n")->sourceAddress ==
          "10.0.0.1");
    CHECK(parseWithFilters("a=source-filter: incl IN IP4 * 0.0.0.0\r\n"
                           "a=source-filter: incl IN IP4 * 10.0.0.2\r\n")->sourceAddress == "10.0.0.2");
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

TEST_CASE("Hearing one source replaces every filter, and hearing none drops them") {
    SDPSession session;
    session.connectionAddress = "239.69.83.171";
    session.sourceAddress = "10.0.0.1";
    session.sourceFilters = {
        *SDPSourceFilter::parse("incl IN IP4 239.69.83.171 10.0.0.1 10.0.0.2"),
        *SDPSourceFilter::parse("excl IN IP4 * 10.0.0.35")};

    session.hearOnly("10.0.0.35");
    CHECK(session.sourceAddress == "10.0.0.35");
    REQUIRE(session.sourceFilters.size() == 1);
    CHECK(session.sourceFilters[0].toString() == "incl IN IP4 239.69.83.171 10.0.0.35");

    session.hearOnly("");
    CHECK(session.sourceAddress.empty());
    CHECK(session.sourceFilters.empty());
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

TEST_CASE("The filter mode is read whatever its case") {
    // RFC 5234 sec 2.3: a literal of the grammar is case-insensitive, and
    // RFC 4570's "incl" and "excl" are two of them.
    const auto session = parseWithFilters("a=source-filter: INCL IN IP4 239.69.83.171 10.0.0.1\r\n"
                                          "a=source-filter: Excl IN IP4 239.69.83.171 10.0.0.66\r\n");
    REQUIRE(session);
    REQUIRE(session->sourceFilters.size() == 2);
    CHECK(session->sourceFilters[0].toString() == "incl IN IP4 239.69.83.171 10.0.0.1");
    CHECK(session->sourceFilters[1].toString() == "excl IN IP4 239.69.83.171 10.0.0.66");
}

TEST_CASE("An unknown source is not written as a filter") {
    // 0.0.0.0 is an interface nobody could name, and no packet comes from it:
    // a filter for it would refuse the whole stream.
    SDPSession own = SDPParser::createDefaultTxSession(
        "Studio A", "0.0.0.0", "239.69.83.171", 5004, 2, 48000);
    CHECK(SDPParser::generate(own).find("source-filter") == std::string::npos);

    // Once the origin is known, that is the source.
    own.originAddress = "192.168.1.100";
    SDPParser::nameOwnSource(own);
    CHECK(SDPParser::generate(own).find("a=source-filter: incl IN IP4 239.69.83.171 192.168.1.100\r\n") !=
          std::string::npos);
}

TEST_CASE("A stream we receive is described with the filters it came with and no other") {
    auto session = parseWithFilters("");
    REQUIRE(session);
    session->sourceAddress = "192.168.1.100";   // as an older saved file has it
    CHECK(SDPParser::generateReceived(*session).find("source-filter") == std::string::npos);

    const std::string line = "a=source-filter: incl IN IP4 239.69.83.171 10.0.0.1 10.0.0.2\r\n";
    const auto filtered = parseWithFilters(line);
    REQUIRE(filtered);
    CHECK(SDPParser::generateReceived(*filtered).find(line) != std::string::npos);

    // Control: our own stream does say where it comes from (RFC 4570 sec 3).
    CHECK(SDPParser::generate(*session).find("source-filter") != std::string::npos);
}

TEST_CASE("A source filter with a part missing is refused") {
    CHECK_FALSE(SDPSourceFilter::parse(""));
    CHECK_FALSE(SDPSourceFilter::parse("incl IN IP4 239.69.83.171"));
    CHECK_FALSE(SDPSourceFilter::parse("only IN IP4 239.69.83.171 10.0.0.1"));
    CHECK(SDPSourceFilter::parse(" incl IN IP4 239.69.83.171  10.0.0.1 ")->toString() ==
          "incl IN IP4 239.69.83.171 10.0.0.1");
}
