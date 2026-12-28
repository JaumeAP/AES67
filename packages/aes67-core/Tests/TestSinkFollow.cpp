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
    return {TestSupport::mixSession(session), at(second)};
}

/// The same with an id of 0, as a sender writes that chose none.
AnnouncedSession unidentified(int session, int second = 0) {
    AnnouncedSession made = mix(session, second);
    made.sessionID = 0;
    return made;
}

/// The same session, sent somewhere else now.
AnnouncedSession sentTo(AnnouncedSession session, int group) {
    session.connectionAddress = "239.69.6." + std::to_string(group);
    return session;
}

const SinkAudio kArriving{State::Arriving, {}};
SinkAudio silentSince(int second) { return {State::Silent, at(second)}; }
SinkAudio waitingSince(int second) { return {State::Waiting, at(second)}; }

/// A sink that goes to the first of what its follower gives.
struct Sink {
    explicit Sink(const SDPSession& session) : takes(session) {}

    /// Somebody points it somewhere else, with these announced.
    void point(const SDPSession& to, const std::vector<AnnouncedSession>& announced) {
        follower = SinkFollower::pointedByHand(takes, to, announced);
        takes = to;
    }

    /// The group it listens to after it was asked at that second.
    int ask(int second, const std::vector<AnnouncedSession>& announced, const SinkAudio& audio) {
        const auto next = follower.next(takes, announced, audio, at(second));
        if (!next.empty()) {
            follower.moved(takes, next.front(), at(second));
            takes = next.front();
        }
        return TestSupport::groupOf(takes);
    }

    SDPSession takes;
    SinkFollower follower;
};

} // namespace

TEST_CASE("What The Packets Say") {
    const int limit = static_cast<int>(kSinkSilentAfter.count());
    CHECK(SinkAudio::at(at(100), std::nullopt, std::nullopt).state == State::NotListening);
    // Packets of the last time it listened say nothing about now.
    CHECK(SinkAudio::at(at(100), std::nullopt, at(100)).state == State::NotListening);
    CHECK(SinkAudio::at(at(100), at(99), at(10)).state == State::Waiting);
    CHECK(SinkAudio::at(at(100), at(99), at(10)).silentSince == at(99));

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
        for (const SinkAudio& audio : {kArriving, waitingSince(5)}) {
            std::vector<AnnouncedSession> announced{mix(2, 10)};
            if (isListed) announced.push_back(mix(1, 5));
            CHECK(Sink(mix(1)).ask(100, announced, audio) == 1);
        }
    }
}

TEST_CASE("A Silent Sink Goes Six Seconds After Its Sender Was Heard Again") {
    // A sender that restarted: the old session is still listed.
    const std::vector<AnnouncedSession> announced{mix(1, 0), mix(2, 12)};
    Sink sink(mix(1));
    CHECK(sink.ask(12, announced, waitingSince(10)) == 1);
    CHECK(sink.ask(17, announced, silentSince(10)) == 1);
    CHECK(sink.ask(18, announced, silentSince(10)) == 2);
}

TEST_CASE("Any Session Of The Sender Tells That It Is Heard") {
    AnnouncedSession named = mix(3, 12);
    named.sessionName = "Other";
    Sink sink(mix(1));
    CHECK(sink.ask(17, {mix(1, 0), mix(2, 16), named}, silentSince(10)) == 1);
    CHECK(sink.ask(18, {mix(1, 0), mix(2, 16), named}, silentSince(10)) == 2);
    // And one of another host does not.
    named.originAddress = "192.168.1.66";
    Sink other(mix(1));
    CHECK(other.ask(18, {mix(1, 0), mix(2, 16), named}, silentSince(10)) == 1);
}

TEST_CASE("A Silent Sink Waits A Minute For A Session That Is Still Announced") {
    // The sender is there, and its audio may be on its way: a device waits for
    // its PTP lock with that.
    const std::vector<AnnouncedSession> announced{mix(1, 11), mix(2, 12)};
    Sink sink(mix(1));
    CHECK(sink.ask(18, announced, silentSince(10)) == 1);
    CHECK(sink.ask(70, announced, silentSince(10)) == 1);
    CHECK(sink.ask(71, announced, silentSince(10)) == 2);
}

TEST_CASE("Of Several The One Heard Last Is The First To Try") {
    SinkFollower follower;
    const auto next = follower.next(mix(1), {mix(1, 0), mix(3, 40), mix(4, 20), mix(2, 30)},
                                    silentSince(10), at(100));
    REQUIRE(next.size() == 3);
    CHECK(next[0].connectionAddress == "239.69.6.3");
    CHECK(next[1].connectionAddress == "239.69.6.2");
    CHECK(next[2].connectionAddress == "239.69.6.4");
}

TEST_CASE("After An Outage A Sink Gives Its Own Audio Time To Come Back") {
    // Neither packets nor announcements: this host's cable, or its sleep.
    Sink sink(mix(1));
    CHECK(sink.ask(70, {mix(1, 0), mix(2, 9)}, silentSince(10)) == 1);
    // The other one is the first to be heard again. The group is joined again
    // within five seconds.
    const std::vector<AnnouncedSession> back{mix(1, 0), mix(2, 71)};
    CHECK(sink.ask(71, back, silentSince(10)) == 1);
    CHECK(sink.ask(76, back, silentSince(10)) == 1);
    SUBCASE("which it does") { CHECK(sink.ask(77, back, kArriving) == 1); }
    SUBCASE("and which it does not") { CHECK(sink.ask(77, back, silentSince(10)) == 2); }
}

TEST_CASE("A Sender That Comes Back Announces Itself Before Its Audio") {
    const std::vector<AnnouncedSession> back{mix(1, 21), mix(2, 20)};
    Sink sink(mix(1));
    CHECK(sink.ask(20, {mix(1, 0), mix(2, 20)}, silentSince(10)) == 1);
    for (int second = 21; second < 80; ++second) {
        CAPTURE(second);
        REQUIRE(sink.ask(second, back, silentSince(10)) == 1);
    }
    CHECK(sink.ask(80, back, silentSince(10)) == 2);
}

TEST_CASE("Two Silent Sessions Do Not Pass A Sink To And Fro") {
    Sink sink(mix(1));
    REQUIRE(sink.ask(71, {mix(1, 11), mix(2, 12)}, silentSince(10)) == 2);
    CHECK(sink.ask(72, {mix(1, 11), mix(2, 12)}, waitingSince(71)) == 2);
    for (int second = 90; second < 360; second += 30) {
        CAPTURE(second);
        CHECK(sink.ask(second, {mix(1, second), mix(2, second)}, silentSince(71)) == 2);
    }
    SUBCASE("until another one is announced") {
        CHECK(sink.ask(361, {mix(1, 360), mix(2, 360), mix(3, 361)}, silentSince(71)) == 3);
        CHECK(sink.ask(369, {mix(1, 368), mix(2, 368), mix(3, 368)}, silentSince(361)) == 3);
    }
    SUBCASE("until the first one is another now") {
        CHECK(sink.ask(361, {sentTo(mix(1, 361), 9), mix(2, 360)}, silentSince(71)) == 9);
    }
    SUBCASE("until the first one ended and is there again") {
        CHECK(sink.ask(360, {mix(2, 360)}, silentSince(71)) == 2);
        CHECK(sink.ask(361, {mix(1, 361), mix(2, 360)}, silentSince(71)) == 1);
    }
    SUBCASE("until packets have come") {
        CHECK(sink.ask(200, {mix(1, 190), mix(2, 190)}, kArriving) == 2);
        CHECK(sink.ask(280, {mix(1, 211), mix(2, 211)}, silentSince(210)) == 1);
    }
    SUBCASE("until five minutes have passed, for the audio may be back there") {
        const std::vector<AnnouncedSession> announced{mix(1, 360), mix(2, 360)};
        CHECK(sink.ask(370, announced, silentSince(71)) == 2);
        CHECK(sink.ask(371, announced, silentSince(71)) == 1);
        for (int second = 372; second < 671; ++second) {
            REQUIRE(sink.ask(second, {mix(1, second), mix(2, second)}, silentSince(371)) == 1);
        }
        CHECK(sink.ask(671, {mix(1, 671), mix(2, 671)}, silentSince(371)) == 2);
    }
}

TEST_CASE("Of Several Silent Sessions Each Is Tried") {
    // Heard at the same second as the ones it has been to, the third one is still
    // the one to try next.
    Sink sink(mix(1));
    const std::vector<AnnouncedSession> first{mix(1, 11), mix(2, 12), mix(3, 11)};
    REQUIRE(sink.ask(71, first, silentSince(10)) == 2);
    const std::vector<AnnouncedSession> then{mix(1, 75), mix(2, 74), mix(3, 73)};
    CHECK(sink.ask(75, then, waitingSince(71)) == 2);
    CHECK(sink.ask(133, then, silentSince(71)) == 3);
    const std::vector<AnnouncedSession> later{mix(1, 135), mix(2, 135), mix(3, 135)};
    CHECK(sink.ask(370, later, silentSince(133)) == 3);
    // And then again, the one it left first before the others.
    CHECK(sink.ask(500, later, silentSince(133)) == 1);

    // Also when its own ended and it may go back at once, to one heard later.
    Sink left(mix(1));
    REQUIRE(left.ask(71, {mix(1, 11), mix(2, 12)}, silentSince(10)) == 2);
    CHECK(left.ask(85, {mix(1, 78), mix(3, 75)}, silentSince(71)) == 3);
}

TEST_CASE("A Session Not Announced Since The Silence Began Is Nowhere To Go") {
    // The sender is heard, by a session of another name, and that one is not: it
    // may have ended with the audio.
    AnnouncedSession named = mix(3, 12);
    named.sessionName = "Other";
    Sink sink(mix(1));
    CHECK(sink.ask(100, {mix(1, 0), mix(2, 9), named}, silentSince(10)) == 1);
    CHECK(sink.ask(100, {mix(1, 0), mix(2, 11), named}, silentSince(10)) == 2);
}

TEST_CASE("A Silent Sink Whose Session Is Not Announced Takes What Is") {
    // Saved before its sender was restarted under another id.
    Sink restored(mix(1));
    CHECK(restored.ask(11, {mix(2, 5)}, waitingSince(10)) == 1);
    CHECK(restored.ask(30, {mix(2, 5)}, silentSince(10)) == 1);
    CHECK(restored.ask(40, {mix(2, 35)}, silentSince(10)) == 1);
    CHECK(restored.ask(41, {mix(2, 35)}, silentSince(10)) == 2);
    // Also what it left.
    Sink sink(mix(1));
    REQUIRE(sink.ask(71, {mix(1, 11), mix(2, 12)}, silentSince(10)) == 2);
    CHECK(sink.ask(81, {mix(1, 75)}, silentSince(71)) == 1);
}

TEST_CASE("A Sink Without Packets To Judge By Goes By The Announcements") {
    for (const SinkAudio& audio : {SinkAudio{}, waitingSince(0)}) {
        Sink sink(mix(1));
        // Its own may only not have been heard yet.
        CHECK(sink.ask(1, {mix(2, 1)}, audio) == 1);
        CHECK(sink.ask(2, {mix(1, 2), mix(2, 1)}, audio) == 1);
        // It was, and ended. While its packets arrive that is not the end.
        CHECK(sink.ask(3, {mix(2, 1)}, kArriving) == 1);
        CHECK(sink.ask(4, {mix(2, 1)}, audio) == 2);
    }
}

TEST_CASE("A Session That Changed Is Followed Whatever Arrives") {
    const std::vector<AnnouncedSession> announced{mix(2, 50), sentTo(mix(1, 40), 9)};
    for (const SinkAudio& audio : {SinkAudio{}, waitingSince(45), kArriving}) {
        SinkFollower follower;
        const auto next = follower.next(mix(1), announced, audio, at(50));
        REQUIRE(next.size() == 1);   // and not another one, when it cannot be
        CHECK(next[0].connectionAddress == "239.69.6.9");
    }
    // Silent for long enough, another one comes after it.
    SinkFollower follower;
    const auto next = follower.next(mix(1), announced, silentSince(30), at(100));
    REQUIRE(next.size() == 2);
    CHECK(next[0].connectionAddress == "239.69.6.9");
    CHECK(next[1].connectionAddress == "239.69.6.2");
}

TEST_CASE("Of Two Descriptions Of Its Session A Sink Keeps The One It Has") {
    CHECK(Sink(mix(1)).ask(50, {mix(1, 40), sentTo(mix(1, 45), 9)}, kArriving) == 1);
}

TEST_CASE("Without A Session Id Only Silence Moves A Sink") {
    // Two live sessions of one host, neither with an id.
    const auto one = unidentified(1, 0);
    const auto two = unidentified(2, 0);
    for (const auto& announced : {std::vector<AnnouncedSession>{one, two},
                                  std::vector<AnnouncedSession>{two}}) {
        CAPTURE(announced.size());
        Sink sink(one);
        CHECK(sink.ask(1, {one, two}, kArriving) == 1);
        for (const SinkAudio& audio : {kArriving, waitingSince(0), SinkAudio{}}) {
            CHECK(sink.ask(100, announced, audio) == 1);
        }
    }
    Sink sink(one);
    CHECK(sink.ask(17, {unidentified(2, 12)}, silentSince(10)) == 1);
    CHECK(sink.ask(18, {unidentified(2, 12)}, silentSince(10)) == 2);
}

TEST_CASE("Two Silent Sessions Without Ids Or Hashes Do Not Pass A Sink To And Fro") {
    // Each takes the other's place in the list at every announcement.
    Sink sink(unidentified(1));
    REQUIRE(sink.ask(18, {unidentified(2, 12)}, silentSince(10)) == 2);
    for (int second = 30; second < 318; second += 15) {
        CAPTURE(second);
        const int heard = second % 30 == 0 ? 1 : 2;
        REQUIRE(sink.ask(second, {unidentified(heard, second)}, silentSince(18)) == 2);
        REQUIRE(sink.ask(second + 10, {unidentified(heard, second)}, silentSince(18)) == 2);
    }
}

TEST_CASE("Packets For Two Sessions Of One Address Do Not Tell Which Is There") {
    // Restarted with another id and rate on the group it had, or changed so by a
    // sender that has no id. The packets that arrive are those of what is
    // announced, and to a receiver they look the same.
    for (const bool hasId : {true, false}) {
        CAPTURE(hasId);
        const AnnouncedSession own = hasId ? mix(1) : unidentified(1);
        AnnouncedSession faster = hasId ? sentTo(mix(2), 1) : own;
        faster.sampleRate = 96000;
        SinkFollower follower;
        CHECK(follower.next(own, {own, faster}, kArriving, at(50)).empty());
        CHECK(follower.next(own, {faster}, kArriving, at(50)).size() == 1);
    }
}

TEST_CASE("A Unicast Session Is Judged By Its Packets Like Any Other") {
    AnnouncedSession own = mix(1, 0);
    own.connectionAddress = "192.168.1.20";
    AnnouncedSession other = mix(2, 20);
    other.connectionAddress = "192.168.1.20";
    other.port = 5010;
    SinkFollower follower;
    CHECK(follower.next(own, {own, other}, kArriving, at(50)).empty());
    CHECK(follower.next(own, {other}, kArriving, at(50)).empty());
    CHECK(follower.next(own, {own, other}, silentSince(10), at(50)).size() == 1);
}

TEST_CASE("What Was Announced When Somebody Pointed A Sink Does Not Take It Back") {
    struct Choice {
        const char* what;
        SDPSession to;
        std::vector<AnnouncedSession> announced;
    };
    const std::vector<AnnouncedSession> both{mix(1, 0), mix(2, 0)};
    for (const Choice& choice :
         {Choice{"a session it had already", mix(1), both},
          Choice{"another group, for the same session", sentTo(mix(1), 99), both},
          Choice{"another group, before its own was heard", sentTo(mix(1), 99), {mix(2, 0)}},
          Choice{"a session nobody announces", mix(7), both}}) {
        for (const bool isChanged : {false, true}) {
            CAPTURE(choice.what);
            CAPTURE(isChanged);
            const int stays = TestSupport::groupOf(choice.to);
            Sink sink(mix(1));
            sink.point(choice.to, choice.announced);
            for (int second = 1; second < 3600; second += 10) {
                CAPTURE(second);
                const std::vector<AnnouncedSession> announced{mix(1, second), mix(2, second)};
                for (const SinkAudio& audio : {SinkAudio{}, waitingSince(0), silentSince(0),
                                               kArriving, silentSince(second)}) {
                    REQUIRE(sink.ask(second + 70, announced, audio) == stays);
                }
            }
            // Ended and there again they are what they were.
            CHECK(sink.ask(3700, {}, silentSince(3600)) == stays);
            CHECK(sink.ask(3800, {mix(2, 3790)}, silentSince(3600)) == stays);
            // What is new since is another matter: one that changed, or started.
            if (isChanged) {
                CHECK(sink.ask(3900, {sentTo(mix(2, 3801), 8)}, silentSince(3700)) == 8);
                continue;
            }
            CHECK(sink.ask(3900, {mix(2, 3800), mix(3, 3801)}, silentSince(3700)) == 3);
            // With that the choice is over.
            CHECK(sink.ask(4000, {mix(2, 3910)}, silentSince(3900)) == 2);
        }
    }
}

TEST_CASE("A Session Somebody Took A Sink From By Its Address Takes It When It Changes") {
    Sink sink(mix(1));
    sink.point(sentTo(mix(1), 99), {mix(1, 0)});
    CHECK(sink.ask(10, {mix(1, 5)}, kArriving) == 99);
    CHECK(sink.ask(20, {sentTo(mix(1, 15), 8)}, kArriving) == 8);
    // And back: that is news too.
    CHECK(sink.ask(30, {mix(1, 25)}, kArriving) == 1);

    // Another PTP clock is a change too, though the packets are the same.
    sink.point(sentTo(mix(1), 99), {mix(1, 25)});
    AnnouncedSession reClocked = mix(1, 35);
    ++reClocked.ptpDomain;
    CHECK(sink.ask(40, {reClocked}, kArriving) == 1);
}

TEST_CASE("What Somebody Chose Holds When The Session They Chose Changes") {
    Sink sink(mix(1));
    sink.point(mix(5), {mix(1, 0), mix(2, 0), mix(5, 0)});
    REQUIRE(sink.ask(10, {mix(1, 5), mix(2, 5), sentTo(mix(5, 9), 8)}, kArriving) == 8);
    CHECK(sink.ask(200, {mix(1, 190), mix(2, 190), sentTo(mix(5, 9), 8)}, silentSince(20)) == 8);
}

TEST_CASE("A Chosen Session That Was Heard Is Followed Though Its Version Stays") {
    // As senders do that never count their versions.
    Sink sink(mix(1));
    sink.point(mix(5), {});
    CHECK(sink.ask(10, {mix(5, 9)}, kArriving) == 5);
    CHECK(sink.ask(20, {sentTo(mix(5, 19), 8)}, kArriving) == 8);
}

TEST_CASE("The Second Leg Of A Pair That Somebody Chose Is Kept") {
    // SAP gives the first one, 1, in the same version as the transport file.
    const AnnouncedSession first = mix(1, 0);
    const SDPSession second = sentTo(mix(1), 2);
    SUBCASE("announced already") {
        Sink sink(mix(5));
        sink.point(second, {first});
        CHECK(sink.ask(100, {mix(1, 90)}, kArriving) == 2);
    }
    SUBCASE("announced later") {
        Sink sink(mix(5));
        sink.point(second, {});
        CHECK(sink.ask(100, {mix(1, 90)}, kArriving) == 2);
        CHECK(sink.ask(200, {mix(1, 190)}, kArriving) == 2);
        AnnouncedSession changed = sentTo(mix(1, 290), 8);
        ++changed.sessionVersion;
        CHECK(sink.ask(300, {changed}, kArriving) == 8);
    }
    SUBCASE("announced later, in another version") {
        Sink sink(mix(5));
        sink.point(second, {});
        AnnouncedSession changed = first;
        ++changed.sessionVersion;
        CHECK(sink.ask(100, {changed}, kArriving) == 1);
    }
}

TEST_CASE("A Move That Was Not Made Is Offered Again") {
    SinkFollower follower;
    const std::vector<AnnouncedSession> announced{mix(1, 0), mix(2, 12)};
    for (int second = 18; second < 100; ++second) {
        REQUIRE(follower.next(mix(1), announced, silentSince(10), at(second)).size() == 1);
    }
}

TEST_CASE("The Source A Controller Chose Goes Along To The Other Session") {
    SDPSession stored = mix(1);
    stored.hearOnly("10.0.0.20");
    stored.sourceChosen = true;
    AnnouncedSession changed = mix(1);
    changed.port = 5010;
    for (const AnnouncedSession& other : {mix(2, 20), changed}) {
        SinkFollower follower;
        const auto next = follower.next(stored, {other}, silentSince(10), at(50));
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
    CHECK(follower.next(mix(1), {named, stranger}, silentSince(10), at(100)).empty());
    CHECK(follower.next(mix(1), {}, silentSince(10), at(100)).empty());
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
