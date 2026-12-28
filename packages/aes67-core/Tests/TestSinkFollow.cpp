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

namespace {

using State = SinkAudio::State;

SinkAudio::TimePoint at(int second) {
    return SinkAudio::TimePoint{} + std::chrono::seconds(1000 + second);
}

/// The n-th session called "Mix" of one host, last announced at that second.
AnnouncedSession mix(int session, int second = 0) {
    SDPSession made = createTestSDP("Mix", 5004, 2, 48000);
    made.sessionID = static_cast<uint64_t>(100 + session);
    made.connectionAddress = "239.69.6." + std::to_string(session);
    return {made, at(second)};
}

SinkAudio silentSince(int second) { return {State::Silent, at(second)}; }

/// Where the sink goes first, "" when it stays.
std::string goes(SinkFollower& follower, const SDPSession& stored,
                 const std::vector<AnnouncedSession>& announced, const SinkAudio& audio) {
    const std::vector<SDPSession> next = follower.next(stored, announced, audio);
    return next.empty() ? "" : next.front().connectionAddress;
}

const std::vector<State> kStates{State::NotListening, State::Waiting, State::Arriving,
                                 State::Silent};

} // namespace

TEST_CASE("What The Packets Say") {
    const int limit = static_cast<int>(kSinkSilentAfter.count());
    CHECK(SinkAudio::at(at(100), std::nullopt, std::nullopt).state == State::NotListening);
    // Packets of the last time it listened say nothing about now.
    CHECK(SinkAudio::at(at(100), std::nullopt, at(100)).state == State::NotListening);
    CHECK(SinkAudio::at(at(100), at(99), at(10)).state == State::Waiting);

    CHECK(SinkAudio::at(at(limit - 1), at(0), std::nullopt).state == State::Waiting);
    CHECK(SinkAudio::at(at(limit), at(0), std::nullopt).state == State::Silent);
    CHECK(SinkAudio::at(at(limit), at(0), std::nullopt).silentSince == at(0));

    CHECK(SinkAudio::at(at(50), at(0), at(50)).state == State::Arriving);
    CHECK(SinkAudio::at(at(50) + kSinkHeardFor, at(0), at(50)).state == State::Waiting);
    CHECK(SinkAudio::at(at(50 + limit - 1), at(0), at(50)).state == State::Waiting);
    CHECK(SinkAudio::at(at(50 + limit), at(0), at(50)).state == State::Silent);
    CHECK(SinkAudio::at(at(50 + limit), at(0), at(50)).silentSince == at(50));
}

TEST_CASE("A Sink That Hears Its Own Session Does Not Go To Another") {
    for (const bool isListed : {true, false}) {
        CAPTURE(isListed);
        for (const State state : {State::Waiting, State::Arriving}) {
            SinkFollower follower;
            std::vector<AnnouncedSession> announced{mix(2, 10)};
            if (isListed) announced.push_back(mix(1, 5));
            CHECK(goes(follower, mix(1), announced, {state, {}}).empty());
        }
    }
}

TEST_CASE("A Sink Whose Session Is Silent Goes To The Other One At Once") {
    SinkFollower follower;
    CHECK(goes(follower, mix(1), {mix(1, 0), mix(2, 20)}, silentSince(10)) == "239.69.6.2");
}

TEST_CASE("Of Several The One Heard Last Is The First To Try") {
    SinkFollower follower;
    const auto next =
        follower.next(mix(1), {mix(1, 0), mix(3, 40), mix(4, 20), mix(2, 30)}, silentSince(10));
    REQUIRE(next.size() == 3);
    CHECK(next[0].connectionAddress == "239.69.6.3");
    CHECK(next[1].connectionAddress == "239.69.6.2");
    CHECK(next[2].connectionAddress == "239.69.6.4");
}

TEST_CASE("Nothing Heard Since The Audio Stopped Is This Host's Silence") {
    // A cable that was pulled out: neither packets nor announcements.
    SinkFollower follower;
    CHECK(goes(follower, mix(1), {mix(1, 0), mix(2, 9)}, silentSince(10)).empty());
    CHECK(goes(follower, mix(1), {mix(1, 0), mix(2, 11)}, silentSince(10)) == "239.69.6.2");
}

TEST_CASE("Two Silent Sessions Do Not Pass A Sink To And Fro") {
    SinkFollower follower;
    REQUIRE(goes(follower, mix(1), {mix(1, 11), mix(2, 12)}, silentSince(10)) == "239.69.6.2");
    CHECK(goes(follower, mix(2), {mix(1, 11), mix(2, 12)}, {State::Waiting, {}}).empty());
    for (int second = 30; second < 300; second += 30) {
        CAPTURE(second);
        CHECK(goes(follower, mix(2), {mix(1, second), mix(2, second)}, silentSince(13)).empty());
    }
    SUBCASE("until another one is announced") {
        CHECK(goes(follower, mix(2), {mix(1, 300), mix(2, 300), mix(3, 301)}, silentSince(13)) ==
              "239.69.6.3");
        CHECK(goes(follower, mix(3), {mix(1, 330), mix(2, 330), mix(3, 330)}, silentSince(302))
                  .empty());
    }
    SUBCASE("until the first one is another now") {
        AnnouncedSession changed = mix(1, 301);
        changed.port = 5010;
        CHECK(goes(follower, mix(2), {changed, mix(2, 300)}, silentSince(13)) == "239.69.6.1");
    }
    SUBCASE("until the first one ended and is there again") {
        CHECK(goes(follower, mix(2), {mix(2, 300)}, silentSince(13)).empty());
        CHECK(goes(follower, mix(2), {mix(1, 330), mix(2, 330)}, silentSince(13)) == "239.69.6.1");
    }
    SUBCASE("until packets have come") {
        CHECK(goes(follower, mix(2), {mix(1, 300), mix(2, 300)}, {State::Arriving, {}}).empty());
        CHECK(goes(follower, mix(2), {mix(1, 330), mix(2, 330)}, silentSince(320)) ==
              "239.69.6.1");
    }
}

TEST_CASE("A Silent Sink Whose Session Is Not Announced Takes What Is") {
    // Saved before its sender was restarted under another id, which was
    // announced before the sink began to listen.
    SinkFollower restored;
    CHECK(goes(restored, mix(1), {mix(2, 5)}, {State::Waiting, {}}).empty());
    CHECK(goes(restored, mix(1), {mix(2, 5)}, silentSince(10)) == "239.69.6.2");
    // Also what it left.
    SinkFollower follower;
    REQUIRE(goes(follower, mix(1), {mix(1, 11), mix(2, 12)}, silentSince(10)) == "239.69.6.2");
    CHECK(goes(follower, mix(2), {mix(1, 11)}, silentSince(20)) == "239.69.6.1");
}

TEST_CASE("A Sink Without Packets To Judge By Goes By The Announcements") {
    for (const State state : {State::NotListening, State::Waiting}) {
        SinkFollower follower;
        // Its own may only not have been heard yet.
        CHECK(goes(follower, mix(1), {mix(2, 1)}, {state, {}}).empty());
        CHECK(goes(follower, mix(1), {mix(1, 2), mix(2, 1)}, {state, {}}).empty());
        // It was, and ended. While its packets arrive that is not the end.
        CHECK(goes(follower, mix(1), {mix(2, 1)}, {State::Arriving, {}}).empty());
        CHECK(goes(follower, mix(1), {mix(2, 1)}, {state, {}}) == "239.69.6.2");
    }
}

TEST_CASE("A Session That Changed Is Followed Whatever Arrives") {
    AnnouncedSession changed = mix(1);
    changed.connectionAddress = "239.69.6.9";
    for (const State state : kStates) {
        SinkFollower follower;
        const auto next = follower.next(mix(1), {mix(2, 50), changed}, {state, {}});
        REQUIRE(next.size() == 1);   // nor another one, when it cannot be
        CHECK(next[0].connectionAddress == "239.69.6.9");
    }
}

TEST_CASE("Packets For Two Sessions Of One Address Do Not Tell Which Is There") {
    // Restarted with another id and rate on the group it had.
    AnnouncedSession faster = mix(2);
    faster.connectionAddress = mix(1).connectionAddress;
    faster.sampleRate = 96000;
    SinkFollower follower;
    CHECK(follower.next(mix(1), {mix(1), faster}, {State::Arriving, {}}).empty());
    CHECK(follower.next(mix(1), {faster}, {State::Arriving, {}}).size() == 1);
}

TEST_CASE("A Unicast Session Is Judged By Its Packets Like Any Other") {
    AnnouncedSession own = mix(1, 0);
    own.connectionAddress = "192.168.1.20";
    AnnouncedSession other = mix(2, 20);
    other.connectionAddress = "192.168.1.20";
    other.port = 5010;
    SinkFollower follower;
    CHECK(follower.next(own, {own, other}, {State::Arriving, {}}).empty());
    CHECK(follower.next(own, {other}, {State::Arriving, {}}).empty());
    CHECK(follower.next(own, {own, other}, silentSince(10)).size() == 1);
}

TEST_CASE("A Sink Somebody Pointed At A Silent Session Stays There") {
    SinkFollower follower = SinkFollower::pointedByHand();
    CHECK(goes(follower, mix(1), {mix(1, 30), mix(2, 30)}, silentSince(10)).empty());
    CHECK(goes(follower, mix(1), {mix(1, 60), mix(2, 60)}, silentSince(10)).empty());
    CHECK(goes(follower, mix(1), {mix(1, 60), mix(2, 60), mix(3, 61)}, silentSince(10)) ==
          "239.69.6.3");
}

TEST_CASE("The Source A Controller Chose Goes Along To The Other Session") {
    SDPSession stored = mix(1);
    stored.hearOnly("10.0.0.20");
    stored.sourceChosen = true;
    AnnouncedSession changed = mix(1);
    changed.port = 5010;
    for (const AnnouncedSession& other : {mix(2, 20), changed}) {
        SinkFollower follower;
        const auto next = follower.next(stored, {other}, silentSince(10));
        REQUIRE(next.size() == 1);
        CHECK(next[0].sourceAddress == "10.0.0.20");
        CHECK(next[0].sourceChosen);
    }
}

TEST_CASE("Sessions Of Another Name Or Host Are Nothing To A Silent Sink") {
    AnnouncedSession named = mix(2, 20);
    named.sessionName = "Other";
    AnnouncedSession stranger = mix(3, 20);
    stranger.originAddress = "192.168.1.66";
    SinkFollower follower;
    CHECK(follower.next(mix(1), {named, stranger}, silentSince(10)).empty());
    CHECK(follower.next(mix(1), {}, silentSince(10)).empty());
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
