//
// TestSinkFollow.cpp
// AES67 macOS Driver
//
// Which announcements a receive stream follows (RAVENNA auto_sinks_update).
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/SinkFollow.h"
#include "support/SdpFixture.h"

using namespace AES67;
using AES67::TestSupport::createTestSDP;
using SFD = SinkFollowDecision;

TEST_CASE("Sink Follow Match And Move") {
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000); // 239.1.1.1
    // Same source re-announces on a new multicast/port.
    SDPSession moved = stored;
    moved.connectionAddress = "239.9.9.9";
    moved.port = 5010;
    CHECK(evaluateSinkFollow(stored, moved) == SFD::Follow);

    // Encoding / rate / ptime / payload changes also count as a move.
    SDPSession reEnc = stored; reEnc.encoding = "L16";
    CHECK(evaluateSinkFollow(stored, reEnc) == SFD::Follow);
    SDPSession reRate = stored; reRate.sampleRate = 96000;
    CHECK(evaluateSinkFollow(stored, reRate) == SFD::Follow);
    SDPSession rePtime = stored; rePtime.ptimeUs = 125;
    CHECK(evaluateSinkFollow(stored, rePtime) == SFD::Follow);
}

TEST_CASE("Sink Follow Unchanged Is No Op") {
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    SDPSession same = stored; // byte-identical transport
    CHECK(evaluateSinkFollow(stored, same) == SFD::Unchanged);
}

TEST_CASE("Sink Follow Not Bound") {
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);

    // Different name -> not our source even if transport differs.
    SDPSession other = createTestSDP("Cam2", 6000, 8, 48000);
    CHECK(evaluateSinkFollow(stored, other) == SFD::NotBound);

    // Empty announced name -> never binds.
    SDPSession nameless = stored; nameless.sessionName = ""; nameless.port = 7000;
    CHECK(evaluateSinkFollow(stored, nameless) == SFD::NotBound);
    // Nor does the one space RFC 4566 sec 5.3 writes for "no meaningful name":
    // two sessions that both have none are not thereby the same one.
    SDPSession storedBlank = stored; storedBlank.sessionName = " ";
    SDPSession blank = nameless; blank.sessionName = " ";
    CHECK(evaluateSinkFollow(storedBlank, blank) == SFD::NotBound);

    // Same name but a different unicast source when both are known.
    SDPSession otherSender = stored;
    otherSender.port = 5010;
    otherSender.sourceAddress = "10.0.0.2";
    SDPSession storedWithSrc = stored; storedWithSrc.sourceAddress = "10.0.0.1";
    CHECK(evaluateSinkFollow(storedWithSrc, otherSender) == SFD::NotBound);

    // Same name, another host. SAP is unauthenticated multicast, so a name
    // on its own is not identity: whoever answers to it could be anybody
    // (2026-09-04 audit).
    SDPSession impostor = stored;
    impostor.port = 5010;
    impostor.connectionAddress = "239.6.6.6";
    impostor.originAddress = "192.168.1.66";
    CHECK(evaluateSinkFollow(stored, impostor) == SFD::NotBound);

    // An announcement that names no origin at all does not bind either, nor
    // does a stored stream that has none to compare against.
    SDPSession anonymous = impostor; anonymous.originAddress = "";
    CHECK(evaluateSinkFollow(stored, anonymous) == SFD::NotBound);
    SDPSession storedAnonymous = stored; storedAnonymous.originAddress = "";
    SDPSession moved = stored; moved.port = 5010;
    CHECK(evaluateSinkFollow(storedAnonymous, moved) == SFD::NotBound);
}

TEST_CASE("Sink Follow Takes A New Source Filter From The Same Source") {
    // The receiver drops what its filter does not list, so a filter it was not
    // told about is a sender it stays deaf to.
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    stored.hearOnly("10.0.0.20");
    SDPSession wider = stored;
    wider.sourceFilters[0].sources.push_back("10.0.0.21");
    CHECK(evaluateSinkFollow(stored, wider) == SFD::Follow);

    // Same session, by name and o=, now sent from another address.
    SDPSession readdressed = stored;
    readdressed.hearOnly("10.0.0.35");
    CHECK(evaluateSinkFollow(stored, readdressed) == SFD::Follow);
    SDPSession unfiltered = stored;
    unfiltered.hearOnly("");
    CHECK(evaluateSinkFollow(stored, unfiltered) == SFD::Follow);
    CHECK(evaluateSinkFollow(stored, stored) == SFD::Unchanged);

    // A filter proves nothing about who announced it: another host's
    // description cannot point the sink at itself.
    SDPSession stranger = readdressed;
    stranger.originAddress = "10.0.0.35";
    CHECK(evaluateSinkFollow(stored, stranger) == SFD::NotBound);
}

TEST_CASE("Sink Follow Channel Count Change") {
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    SDPSession wider = stored;
    wider.connectionAddress = "239.9.9.9";
    wider.numChannels = 16; // moved AND re-widened
    CHECK(evaluateSinkFollow(stored, wider) == SFD::ChannelCountChanged);
}

TEST_CASE("A Made-Up Name Is Known For One") {
    SDPSession nameless = createTestSDP("-", 5004, 2, 48000);
    nameless.connectionAddress = "239.1.1.1";
    CHECK(madeUpName(nameless) == "239.1.1.1:5004");
    CHECK(madeUpName(nameless, 2) == "239.1.1.1:5004 (2)");
    for (const int number : {1, 2, 13}) CHECK(isMadeUpName(madeUpName(nameless, number)));
    for (const char* name : {"", "-", "Cam1", "Cam1:5004", "239.1.1.1", "239.1.1.1:",
                             "239.1.1.1:70000"}) {
        CAPTURE(name);
        CHECK_FALSE(isMadeUpName(name));
    }
}

TEST_CASE("Only A Made-Up Name Lets A Nameless Session In") {
    SDPSession announced = createTestSDP("-", 5010, 2, 48000);
    announced.sessionID = 7;
    SDPSession stored = announced;
    stored.port = 5004;
    for (const char* name : {"239.1.1.1:5004", "239.1.1.1:5004 (2)"}) {
        stored.sessionName = name;
        CAPTURE(name);
        CHECK(evaluateSinkFollow(stored, announced) == SFD::Follow);
    }
    // A stream that had a name of its own is not this session's, and neither
    // is one whose sender gives every session the id 0.
    stored.sessionName = "Cam1";
    CHECK(evaluateSinkFollow(stored, announced) == SFD::NotBound);
    stored.sessionName = "239.1.1.1:5004";
    stored.sessionID = announced.sessionID = 0;
    CHECK(evaluateSinkFollow(stored, announced) == SFD::NotBound);
}

TEST_CASE("A Sink Saved From The Second Leg Of A Pair Follows Its Source") {
    // Files from before the parser chose the first leg of a redundant pair
    // (RFC 7104) hold the second one's port and source, and no filter list.
    const auto announced = SDPParser::parseString(
        "v=0\r\no=- 7 1 IN IP4 192.168.1.50\r\ns=Pair\r\nt=0 0\r\na=group:DUP one two\r\n"
        "m=audio 5004 RTP/AVP 97\r\nc=IN IP4 239.69.0.1/32\r\na=rtpmap:97 L24/48000/2\r\n"
        "a=source-filter: incl IN IP4 239.69.0.1 192.168.1.50\r\na=mid:one\r\n"
        "m=audio 5006 RTP/AVP 97\r\nc=IN IP4 239.69.0.2/32\r\na=rtpmap:97 L24/48000/2\r\n"
        "a=source-filter: incl IN IP4 239.69.0.2 192.168.1.51\r\na=mid:two\r\n");
    REQUIRE(announced.has_value());
    REQUIRE(announced->port == 5004);

    SDPSession stored = *announced;
    stored.port = 5006;
    stored.connectionAddress = "239.69.0.2";
    stored.sourceAddress = "192.168.1.51";
    stored.sourceFilters.clear();
    CHECK(evaluateSinkFollow(stored, *announced) == SFD::Follow);
}
