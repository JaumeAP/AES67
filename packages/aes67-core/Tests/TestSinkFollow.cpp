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

    // So does another clock, though the packets are the same.
    SDPSession reClocked = stored; reClocked.ptpDomain = stored.ptpDomain + 1;
    CHECK(evaluateSinkFollow(stored, reClocked) == SFD::Follow);
    CHECK(sameTransport(stored, reClocked));
}

TEST_CASE("Sink Follow Unchanged Is No Op") {
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    SDPSession same = stored; // byte-identical transport
    CHECK(evaluateSinkFollow(stored, same) == SFD::Unchanged);
}

TEST_CASE("A Sink Follows A Sender That Names Another Grandmaster") {
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    stored.ptpMasterMAC = "00-60-2B-11-22-33";
    SDPSession moved = stored;
    moved.ptpMasterMAC = "00-11-22-33-44-55";
    CHECK(evaluateSinkFollow(stored, moved) == SFD::Follow);
    CHECK(evaluateSinkFollow(stored, stored) == SFD::Unchanged);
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

    // Same name, another host. SAP is unauthenticated multicast, so a name
    // on its own is not identity: whoever answers to it could be anybody
    // (2026-09-04 audit).
    SDPSession impostor = stored;
    impostor.port = 5010;
    impostor.connectionAddress = "239.6.6.6";
    impostor.originAddress = "192.168.1.66";
    CHECK(evaluateSinkFollow(stored, impostor) == SFD::OtherOrigin);

    // An announcement that names no origin at all does not bind either, nor
    // does a stored stream that has none to compare against.
    SDPSession anonymous = impostor; anonymous.originAddress = "";
    CHECK(evaluateSinkFollow(stored, anonymous) == SFD::OtherOrigin);
    SDPSession storedAnonymous = stored; storedAnonymous.originAddress = "";
    SDPSession moved = stored; moved.port = 5010;
    CHECK(evaluateSinkFollow(storedAnonymous, moved) == SFD::OtherOrigin);
}

TEST_CASE("An Announcement Counts Only From The Host It Names As Its Origin") {
    SDPSession announced = createTestSDP("Cam1", 5004, 8, 48000);
    announced.originAddress = "192.168.1.50";
    CHECK(isFromItsOrigin(announced, "192.168.1.50"));
    CHECK_FALSE(isFromItsOrigin(announced, "192.168.1.66"));
    CHECK_FALSE(isFromItsOrigin(announced, ""));
    announced.originAddress = "";
    CHECK_FALSE(isFromItsOrigin(announced, "192.168.1.50"));
    CHECK_FALSE(isFromItsOrigin(announced, ""));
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
    CHECK(evaluateSinkFollow(stored, stranger) == SFD::OtherOrigin);
}

TEST_CASE("Sink Follow Channel Count Change") {
    // Not a thing a sink can do, and not a thing to pass over either: whoever
    // moves the sink refuses it and says so.
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    SDPSession wider = stored;
    wider.numChannels = 16;
    CHECK(evaluateSinkFollow(stored, wider) == SFD::Follow);
    wider.connectionAddress = "239.9.9.9"; // moved AND re-widened
    CHECK(evaluateSinkFollow(stored, wider) == SFD::Follow);
}

TEST_CASE("A Sink Follows Its Sender By The Sender's Name") {
    // "Stream 1" here, pointed at a host's "Stream 2".
    SDPSession stored = createTestSDP("Stream 1", 5004, 8, 48000);
    stored.senderName = "Stream 2";

    SDPSession second = stored;
    second.senderName.reset();
    second.sessionName = "Stream 2";
    CHECK(evaluateSinkFollow(stored, second) == SFD::Unchanged);
    second.connectionAddress = "239.9.9.9";
    CHECK(evaluateSinkFollow(stored, second) == SFD::Follow);

    // The same host's stream that is called what the sink is.
    SDPSession first = second;
    first.sessionName = "Stream 1";
    CHECK(evaluateSinkFollow(stored, first) == SFD::NotBound);

    // Without it, as in the files of earlier versions, the name is the sink's.
    stored.senderName.reset();
    CHECK(evaluateSinkFollow(stored, first) == SFD::Follow);
    CHECK(evaluateSinkFollow(stored, second) == SFD::NotBound);
}

TEST_CASE("A Named Sink Follows A Nameless Sender By Its o= Line") {
    SDPSession stored = createTestSDP("Stream 1", 5004, 8, 48000);
    stored.senderName = "-";
    stored.sessionID = 7;
    SDPSession announced = stored;
    announced.senderName.reset();
    announced.sessionName = " ";
    announced.connectionAddress = "239.9.9.9";
    CHECK(evaluateSinkFollow(stored, announced) == SFD::Follow);
    announced.sessionID = 8;
    CHECK(evaluateSinkFollow(stored, announced) == SFD::NotBound);
    // Another host's says nothing about this one, though it is written alike.
    announced.sessionName = "-";
    announced.originAddress = "192.168.1.66";
    CHECK(evaluateSinkFollow(stored, announced) == SFD::NotBound);
    announced.originAddress = stored.originAddress;

    // Its own name is no longer anybody's to announce.
    announced.sessionName = "Stream 1";
    CHECK(evaluateSinkFollow(stored, announced) == SFD::NotBound);
}

TEST_CASE("A Source A Controller Chose Stays When The Sender Announces Another") {
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    stored.hearOnly("10.0.0.20");
    stored.sourceChosen = true;

    SDPSession announced = stored;
    announced.sourceChosen = false;
    announced.hearOnly("10.0.0.35");
    CHECK(evaluateSinkFollow(stored, announced) == SFD::Unchanged);

    // The sender moves: the sink goes along, still with the one it was given.
    announced.setDestination("239.9.9.9");
    CHECK(evaluateSinkFollow(stored, announced) == SFD::Follow);
    const SDPSession followed = asFollowedBy(stored, announced);
    CHECK(followed.connectionAddress == "239.9.9.9");
    CHECK(followed.sourceAddress == "10.0.0.20");
    REQUIRE(followed.sourceFilters.size() == 1);
    CHECK(followed.sourceFilters[0].toString() == "incl IN IP4 239.9.9.9 10.0.0.20");
    CHECK(followed.sourceChosen);

    // Any source at all is a choice too.
    stored.hearOnly("");
    CHECK(asFollowedBy(stored, announced).sourceFilters.empty());
    // And with none made, the sender's is the one.
    stored.sourceChosen = false;
    CHECK(asFollowedBy(stored, announced).sourceFilters == announced.sourceFilters);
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
