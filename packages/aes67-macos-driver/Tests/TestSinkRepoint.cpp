//
// TestSinkRepoint.cpp
// AES67 macOS Driver
//
// A receive stream that is moved to another transport while it exists, by its
// source's announcement or by a controller: which one moves, and what it keeps.
// None of them listens; TestSinkRepointNetwork moves one that does.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/ConnectionAPIServer.h"
#include "NetworkEngine/Discovery/SAPSessionList.h"
#include "NetworkEngine/Discovery/SessionReader.h"
#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/StreamManager.h"
#include "support/ConfigFile.h"
#include "support/ManagerFixture.h"
#include "support/SapPacket.h"
#include "support/SdpFixture.h"

#include <chrono>
#include <map>
#include <string>
#include <vector>

using namespace AES67;
using AES67::TestSupport::ConfigFile;
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;
using AES67::TestSupport::ManagerFixture;
using AES67::TestSupport::mixSession;

namespace {

/// How many sinks follow this, announced on its own.
size_t follow(ManagerFixture& fixture, const SDPSession& announced) {
    return fixture.manager.followAnnounced({announced});
}

} // namespace

TEST_CASE("A Followed Sink Keeps Its Routes, Interface And Buffer Depth") {
    const ConfigFile file("routed");

    SDPSession saved = createTestSDP("Routed", 5004, 2, 48000);
    saved.originAddress = "192.168.1.50";
    saved.connectionAddress = "239.69.6.1";
    saved.sourceAddress = "192.168.1.50";
    ChannelMapping mapping = createTestMapping(2, 4);
    mapping.routes = {{0, 9}, {1, 5}, {1, 20}};
    PersistedStreamConfig config = StreamConfigManager::createConfig(saved, mapping);
    config.jitterBufferDepth = 512;
    config.networkInterface = "lo0";

    // As a version without the list of filters wrote it.
    std::string text = StreamConfigManager::toJSON({config});
    const std::string field = "\"sourceFilters\": [],";
    REQUIRE(text.find(field) != std::string::npos);
    text.erase(text.find(field), field.size());
    file.write(text);

    ManagerFixture restored;
    REQUIRE(restored.manager.loadSavedStreams() == SavedStatus::Read);
    REQUIRE(restored.manager.getActiveStreams().size() == 1);
    const StreamID id = restored.manager.getActiveStreams().front().id;

    // Nothing moved: the source only says now what its filter is.
    SDPSession announced = saved;
    announced.hearOnly("192.168.1.50");
    CHECK(follow(restored,announced) == 1);

    CHECK(file.text().find("\"networkInterface\": \"lo0\"") != std::string::npos);
    const auto written = StreamConfigManager().loadConfig();
    REQUIRE(written.has_value());
    REQUIRE(written->size() == 1);
    CHECK(written->front().mapping.streamID == id);
    CHECK(written->front().mapping.routes == mapping.routes);
    CHECK(written->front().jitterBufferDepth == 512);
    CHECK(written->front().sdp.sourceFilters == announced.sourceFilters);

    REQUIRE(restored.manager.hasStream(id));
    CHECK(restored.manager.getMapping(id)->routes == mapping.routes);
}

TEST_CASE("A Sink Moves When The Device Has No Channel Left And Alone On Its Clock") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    fixture.manager.setUsableChannelCount(2);
    SDPSession session = createTestSDP("Full", 5004, 2, 48000);
    session.ptpMasterMAC = "00-1B-21-AC-B5-4F-00-01";
    const StreamID id = fixture.manager.addStream(session);
    REQUIRE_FALSE(id.isNull());

    // Its own channels and its own clock are what it gives up by moving.
    SDPSession moved = session;
    moved.connectionAddress = "239.69.6.3";
    moved.ptpMasterMAC = "00-1B-21-AC-B5-4F-00-02";
    CHECK(fixture.manager.repointReceiveStream(id, moved));
    CHECK(fixture.manager.getActiveGrandmaster() == moved.ptpMasterMAC);

    // Another stream's clock is not.
    fixture.manager.setUsableChannelCount(4);
    SDPSession other = moved;
    other.sessionName = "Other";
    REQUIRE_FALSE(fixture.manager.addStream(other).isNull());
    CHECK_FALSE(fixture.manager.repointReceiveStream(id, session));
}

TEST_CASE("A Controller Moves The Sink It Names And Not Another Of That Name") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    SDPSession first = createTestSDP("Mix", 5004, 2, 48000);
    first.originAddress = "192.168.1.50";
    first.connectionAddress = "239.69.6.1";
    SDPSession second = first;
    second.originAddress = "192.168.1.60";
    second.connectionAddress = "239.69.6.2";
    const StreamID kept = fixture.manager.addStream(first);
    const StreamID named = fixture.manager.addStream(second);
    REQUIRE_FALSE(kept.isNull());
    REQUIRE_FALSE(named.isNull());

    SDPSession wanted = first;
    wanted.sessionName = "What its sender calls it";
    wanted.connectionAddress = "239.69.6.9";
    CHECK(fixture.manager.repointReceiveStream(named, wanted));
    CHECK(fixture.manager.getStreamInfo(kept)->multicast.ip == "239.69.6.1");
    CHECK(fixture.manager.getStreamInfo(named)->multicast.ip == "239.69.6.9");
    CHECK(fixture.manager.getStreamInfo(named)->name == "Mix");

    // Both are there with the ids to name them by.
    std::map<StreamID, std::string> listening;
    for (const auto& [id, session] : fixture.manager.getReceiveStreams()) {
        listening[id] = session.connectionAddress;
    }
    CHECK(listening == std::map<StreamID, std::string>{{kept, "239.69.6.1"},
                                                       {named, "239.69.6.9"}});
}

TEST_CASE("A Controller's Patch Is Not The Automatic Follow It Can Be Switched Off With") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    SDPSession original = createTestSDP("Controller Patch", 5004, 2, 48000);
    original.originAddress = "192.168.1.50";
    const StreamID id = fixture.manager.addStream(original);
    REQUIRE_FALSE(id.isNull());

    SDPSession moved = original;
    moved.connectionAddress = "239.69.9.9";
    fixture.manager.setAutoSinkFollow(false);
    CHECK(follow(fixture,moved) == 0);

    // The same move, asked for by a controller: applied, because the switch
    // is about following announcements and not about obeying IS-05.
    CHECK(fixture.manager.repointReceiveStream(id, moved));
    CHECK(fixture.manager.getStreamInfo(id)->multicast.ip == "239.69.9.9");

    // Pointed at another sender's stream, the sink is that sender's: the one
    // it left cannot take it back by announcing itself again.
    SDPSession other = moved;
    other.connectionAddress = "239.69.9.10";
    other.originAddress = "192.168.1.60";
    other.hearOnly("192.168.1.60");
    CHECK(fixture.manager.repointReceiveStream(id, other));
    fixture.manager.setAutoSinkFollow(true);
    CHECK(follow(fixture,moved) == 0);
}

TEST_CASE("A Nameless Stream Follows Its Own Session And A Controller") {
    // The stream goes by a name made up here, and its sender goes on
    // announcing none. What is left to know it by is the o= line, whose user
    // name, session id and address identify a session (RFC 4566 sec 5.2).
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    const std::string name = "239.69.7.1:5004";
    const auto listensAt = [&fixture, &name] {
        const std::vector<SDPSession> sessions = fixture.manager.getReceiveSessions();
        REQUIRE(sessions.size() == 1);
        CHECK(sessions.front().sessionName == name);
        return sessions.front().connectionAddress;
    };

    SDPSession session = createTestSDP("-", 5004, 2, 48000);
    session.sessionID = 7;
    session.connectionAddress = "239.69.7.1";
    session.hearOnly("192.168.1.100");
    const StreamID id = fixture.manager.addStream(session);
    REQUIRE_FALSE(id.isNull());

    // Again as it was, then moved, then moved again: known each time, under
    // the name it was first given.
    CHECK(follow(fixture,session) == 0);
    SDPSession moved = session;
    moved.setDestination("239.69.7.2");
    CHECK(follow(fixture,moved) == 1);
    CHECK(listensAt() == "239.69.7.2");
    moved.sessionName = " ";   // the other way to write no name
    moved.setDestination("239.69.7.3");
    CHECK(follow(fixture,moved) == 1);
    CHECK(listensAt() == "239.69.7.3");

    // Another nameless session, by any part of what identifies one.
    for (const int part : {0, 1, 2}) {
        SDPSession other = moved;
        other.setDestination("239.69.7.4");
        if (part == 0) other.sessionID = 8;
        if (part == 1) other.originUsername = "studio";
        if (part == 2) other.originAddress = "192.168.1.101";
        CAPTURE(part);
        CHECK(follow(fixture,other) == 0);
    }

    // A controller names the sink. Its transport file is another sender's,
    // nameless too, and from then on that is the sender to follow.
    SDPSession patched = moved;
    patched.sessionID = 9;
    patched.originAddress = "192.168.1.60";
    patched.setDestination("239.69.7.5");
    patched.hearOnly("192.168.1.60");
    CHECK(fixture.manager.repointReceiveStream(id, patched));
    CHECK(listensAt() == "239.69.7.5");
    moved.setDestination("239.69.7.6");
    CHECK(follow(fixture,moved) == 0);
    patched.sessionName = "-";
    patched.setDestination("239.69.7.7");
    ++patched.sessionVersion;  // RFC 4566 sec 5.2: or it would be what the file said
    CHECK(follow(fixture,patched) == 1);
    CHECK(listensAt() == "239.69.7.7");
}

TEST_CASE("A Sink Patched Where It Already Listens Is The New Sender's") {
    // Two senders take turns on one group, a main and its spare. Nothing about
    // the packets changes, and whose announcements to follow does.
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    SDPSession main = createTestSDP("Mix", 5004, 2, 48000);
    main.originAddress = "192.168.1.50";
    main.connectionAddress = "239.69.6.1";
    const StreamID id = fixture.manager.addStream(main);
    REQUIRE_FALSE(id.isNull());

    SDPSession spare = main;
    spare.originAddress = "192.168.1.60";
    CHECK(fixture.manager.repointReceiveStream(id, spare));

    main.connectionAddress = "239.69.6.2";
    CHECK(follow(fixture,main) == 0);
    spare.connectionAddress = "239.69.6.3";
    ++spare.sessionVersion;
    CHECK(follow(fixture,spare) == 1);
}

TEST_CASE("A Sink Pointed At A Stream Of Another Name Follows That One") {
    // One host with "Stream 1" and "Stream 2", and a sink that is called like
    // the first and was pointed at the second.
    const ConfigFile file("other-name");
    SDPSession first = createTestSDP("Stream 1", 5004, 2, 48000);
    first.originAddress = "192.168.1.60";
    first.connectionAddress = "239.69.6.1";
    SDPSession second = first;
    second.sessionName = "Stream 2";
    second.connectionAddress = "239.69.6.2";
    {
        ManagerFixture fixture;
        fixture.manager.loadSavedStreams();   // none: what comes next is saved
        const StreamID id = fixture.manager.addStream(first);
        REQUIRE_FALSE(id.isNull());
        REQUIRE(fixture.manager.repointReceiveStream(id, second));
        CHECK(follow(fixture,first) == 0);
        second.connectionAddress = "239.69.6.3";
        CHECK(follow(fixture,second) == 1);
        CHECK(fixture.manager.getStreamInfo(id)->multicast.ip == "239.69.6.3");
        CHECK(fixture.manager.getStreamInfo(id)->name == "Stream 1");
    }

    // And after a restart.
    ManagerFixture restored;
    REQUIRE(restored.manager.loadSavedStreams() == SavedStatus::Read);
    CHECK(follow(restored,first) == 0);
    second.connectionAddress = "239.69.6.4";
    CHECK(follow(restored,second) == 1);

    // Pointed back at the one it is called after, it is that one's again.
    const StreamID id = restored.manager.getActiveStreams().front().id;
    REQUIRE(restored.manager.repointReceiveStream(id, first));
    CHECK(follow(restored,second) == 0);
    first.connectionAddress = "239.69.6.5";
    CHECK(follow(restored,first) == 1);
}

TEST_CASE("A Source A Controller Chose Is Kept Through Announcements And A Restart") {
    const ConfigFile file("chosen-source");
    SDPSession announced = createTestSDP("Cam1", 5004, 2, 48000);
    announced.originAddress = "192.168.1.60";
    announced.connectionAddress = "239.69.6.1";
    announced.hearOnly("192.168.1.60");
    const auto source = [](const ManagerFixture& fixture) {
        return fixture.manager.getReceiveSessions().front().sourceAddress;
    };
    {
        ManagerFixture fixture;
        fixture.manager.loadSavedStreams();   // none: what comes next is saved
        const StreamID id = fixture.manager.addStream(announced);
        REQUIRE_FALSE(id.isNull());
        SDPSession wanted = announced;
        ConnectionPatch patch;
        patch.sourceAddress = "192.168.1.61";
        patchAddresses(wanted, patch);
        REQUIRE(fixture.manager.repointReceiveStream(id, wanted));
        CHECK(follow(fixture,announced) == 0);
        CHECK(source(fixture) == "192.168.1.61");
    }
    ManagerFixture restored;
    REQUIRE(restored.manager.loadSavedStreams() == SavedStatus::Read);
    CHECK(follow(restored,announced) == 0);
    announced.setDestination("239.69.6.2");
    CHECK(follow(restored,announced) == 1);
    CHECK(source(restored) == "192.168.1.61");
    CHECK(restored.manager.getReceiveSessions().front().sourceFilters.front().destination ==
          "239.69.6.2");
}

TEST_CASE("Sinks Of One Source Have All Moved When The First Is Reported") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    SDPSession session = createTestSDP("Mix", 5004, 2, 48000);
    session.connectionAddress = "239.69.6.1";
    REQUIRE_FALSE(fixture.manager.addStream(session).isNull());
    REQUIRE_FALSE(fixture.manager.addStream(session).isNull());

    std::vector<int> moved;
    fixture.manager.setStreamStatusCallback([&](const StreamInfo&) {
        int there = 0;
        for (const SDPSession& sink : fixture.manager.getReceiveSessions()) {
            there += sink.connectionAddress == "239.69.6.2";
        }
        moved.push_back(there);
    });
    session.connectionAddress = "239.69.6.2";
    CHECK(follow(fixture,session) == 2);
    CHECK(moved == std::vector<int>{2, 2});
}

namespace {

/// One host that announces sessions called "Mix", the n-th at 239.69.6.<n>, and
/// sinks that follow them as the driver has them do. What is announced, and until
/// when, is in TestSAPSessionList. None of them listens, so there are no packets
/// to judge by: with them, it is in TestSinkFollow and TestSinkRepointNetwork.
class MixPlant {
public:
    MixPlant() { fixture_.manager.setAutoSave(false); }

    void addSink(int session) {
        sinks_.push_back(fixture_.manager.addStream(mixSession(session)));
        REQUIRE_FALSE(sinks_.back().isNull());
    }

    /// The session each sink takes.
    std::vector<int> sinks() const {
        std::vector<int> taken;
        for (const StreamID& id : sinks_) {
            const std::string at = fixture_.manager.getStreamInfo(id)->multicast.ip;
            taken.push_back(std::stoi(at.substr(at.rfind('.') + 1)));
        }
        return taken;
    }

    void announce(int session, int second) {
        list_.take(packet(session, second, false));
        follow(second);
    }

    void withdraw(int session, int second) {
        list_.withdraw(packet(session, second, true));
        follow(second);
    }

private:
    static std::chrono::steady_clock::time_point at(int second) {
        return std::chrono::steady_clock::time_point{} + std::chrono::seconds(second);
    }

    SAPAnnouncement packet(int session, int second, bool isDeletion) const {
        const std::string text = isDeletion ? "" : SDPParser::generate(mixSession(session));
        const std::string bytes =
            TestSupport::sapPacket(static_cast<uint8_t>(session), text, isDeletion);
        SAPAnnouncement heard =
            SAPListener::parseAnnouncement(bytes.data(), bytes.size(), "192.168.1.50");
        heard.lastSeen = at(second);
        return heard;
    }

    void follow(int second) {
        reader_.read(list_.current(at(second)));
        fixture_.manager.followAnnounced(reader_.sessions(), at(second));
    }

    ManagerFixture fixture_;
    SAPSessionList list_;
    SessionReader reader_;
    std::vector<StreamID> sinks_;
};

using Sinks = std::vector<int>;

} // namespace

TEST_CASE("A Sink Stays With Its Session While That Is Announced, And Then Goes To Another") {
    for (const int period : {30, 300}) {
        CAPTURE(period);
        MixPlant plant;
        plant.addSink(1);
        int second = 0;
        for (int round = 0; round < 10; ++round, second += period) {
            plant.announce(1, second);
            plant.announce(2, second + period / 2);
            CHECK(plant.sinks() == Sinks{1});
        }
        // The first is not announced any more, nor was it withdrawn. Since its
        // last time the second was announced once already, half a period later.
        for (int alone = 0; alone < 2; ++alone, second += period) {
            plant.announce(2, second + period / 2);
            REQUIRE(plant.sinks() == Sinks{1});
        }
        plant.announce(2, second + period / 2);
        CHECK(plant.sinks() == Sinks{2});
        // Announced again it is there, and the sink stays where it is now.
        for (int round = 0; round < 10; ++round) {
            second += period;
            plant.announce(1, second);
            CHECK(plant.sinks() == Sinks{2});
            plant.announce(2, second + period / 2);
            CHECK(plant.sinks() == Sinks{2});
        }
    }
}

TEST_CASE("Sinks That Do Not Listen Yet Are Not Taken By The First Session Heard") {
    // When the driver starts: each one's own may be announced a moment later.
    MixPlant plant;
    for (const int session : {1, 2, 3}) plant.addSink(session);
    for (int second = 0; second < 600; second += 30) {
        for (const int session : {2, 3, 1}) {
            plant.announce(session, second + session);
            CHECK(plant.sinks() == Sinks{1, 2, 3});
        }
    }
    plant.withdraw(3, 600);
    CHECK(plant.sinks()[2] != 3);
}

TEST_CASE("Only The Host A Session Names As Its Origin Moves A Sink") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    REQUIRE_FALSE(fixture.manager.addStream(mixSession(1)).isNull());
    const auto announcedBy = [](const std::string& host, const SDPSession& session) {
        SAPAnnouncement heard;
        heard.sessionDescription = SDPParser::generate(session);
        heard.sessionName = session.sessionName;
        heard.sourceAddress = host;
        return heard;
    };
    SessionReader reader;
    const auto follow = [&](const std::vector<SAPAnnouncement>& heard) {
        reader.read(heard);
        return fixture.manager.followAnnounced(reader.sessions());
    };
    SDPSession moved = mixSession(1);
    moved.connectionAddress = "239.69.6.9";
    SDPSession honest = mixSession(6);
    honest.originAddress = "192.168.1.66";

    const SAPAnnouncement forged = announcedBy("192.168.1.66", moved);
    CHECK(follow({forged}) == 0);
    // Nor in the company of one that is that host's own, whichever comes first.
    CHECK(follow({forged, announcedBy("192.168.1.66", honest)}) == 0);
    CHECK(follow({announcedBy("192.168.1.66", honest), forged}) == 0);
    CHECK(follow({announcedBy("192.168.1.50", moved)}) == 1);
}

TEST_CASE("A Sink Pointed At An Address Alone Stays There While Its Old Sender Repeats Itself") {
    // An IS-05 patch without a transport file: the sink keeps the sender's name
    // and origin.
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    const StreamID id = fixture.manager.addStream(mixSession(1));
    SUBCASE("which was heard before") { CHECK(follow(fixture, mixSession(1)) == 0); }
    SUBCASE("which was not") {}
    SDPSession wanted = mixSession(1);
    ConnectionPatch patch;
    patch.multicastAddress ="239.69.6.99";
    patchAddresses(wanted, patch);
    REQUIRE(fixture.manager.repointReceiveStream(id, wanted));
    for (int second = 0; second < 3; ++second) CHECK(follow(fixture, mixSession(1)) == 0);
    CHECK(fixture.manager.getStreamInfo(id)->multicast.ip == "239.69.6.99");

    // Until it says something else.
    SDPSession moved = mixSession(1);
    moved.connectionAddress = "239.69.6.9";
    CHECK(follow(fixture, moved) == 1);
}

TEST_CASE("What Somebody Chose Holds When The Sink Follows The Session They Chose") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    const StreamID id = fixture.manager.addStream(mixSession(1));
    REQUIRE(fixture.manager.followAnnounced({mixSession(1), mixSession(5)}) == 0);
    REQUIRE(fixture.manager.repointReceiveStream(id, mixSession(5)));
    SDPSession moved = mixSession(5);
    moved.connectionAddress = "239.69.6.8";
    CHECK(fixture.manager.followAnnounced({mixSession(1), moved}) == 1);
    // The chosen one ends, and what it was taken from is not what was wanted.
    CHECK(fixture.manager.followAnnounced({mixSession(1)}) == 0);
    CHECK(fixture.manager.followAnnounced({mixSession(1), mixSession(2)}) == 1);
    CHECK(fixture.manager.getStreamInfo(id)->multicast.ip == "239.69.6.2");
}

TEST_CASE("A Gap In What This Host Hears Moves No Sink") {
    // Two live sessions, every 30 s each. Then nothing arrives for a while, and
    // the one that no sink takes is the first to be heard again.
    for (int gap = 30; gap <= 3000; gap += 30) {
        CAPTURE(gap);
        MixPlant plant;
        plant.addSink(1);
        int second = 0;
        for (int outage = 0; outage < 5; ++outage) {
            for (int round = 0; round < 4; ++round, second += 30) {
                plant.announce(1, second);
                plant.announce(2, second + 15);
            }
            second += gap;
            plant.announce(2, second - 15);
            CHECK(plant.sinks() == Sinks{1});
        }
    }
}

TEST_CASE("The Loss Of One Of Three Sessions Moves Only The Sinks That Took It") {
    const auto announceFor = [](MixPlant& plant, const std::vector<int>& sessions, int from,
                                int until) {
        for (int second = from; second < until; second += 30) {
            for (const int session : sessions) plant.announce(session, second + session);
        }
    };
    MixPlant plant;
    // Added once they are heard: until then the first one is all there is.
    announceFor(plant, {1, 2, 3}, 0, 150);
    for (const int session : {1, 2, 3}) plant.addSink(session);
    announceFor(plant, {1, 2, 3}, 150, 300);
    REQUIRE(plant.sinks() == Sinks{1, 2, 3});
    SUBCASE("silent") {
        announceFor(plant, {1, 3}, 300, 360);
        CHECK(plant.sinks() == Sinks{1, 2, 3});
        announceFor(plant, {1, 3}, 360, 600);
    }
    SUBCASE("withdrawn, by a deletion to each SAP group") {
        plant.withdraw(2, 300);
        plant.withdraw(2, 300);
    }
    const Sinks after = plant.sinks();
    CHECK(after[0] == 1);
    CHECK(after[1] != 2);
    CHECK(after[2] == 3);
    // And nothing moves any more, also when the lost one is back.
    announceFor(plant, {1, 2, 3}, 600, 1200);
    CHECK(plant.sinks() == after);
}

TEST_CASE("Sessions At The Pace Of RFC 2974 Keep Their Sinks") {
    MixPlant plant;
    plant.addSink(1);
    SUBCASE("with an announcement that is lost") {
        // Sec 3.1: 300 s, and up to a third more or less each time.
        int first = 0;
        int second = 10;
        for (const int interval : {200, 400, 300, 200, 200, 710, 300, 200, 400, 200, 700, 200}) {
            plant.announce(1, first += interval);
            for (; second < first; second += 230) plant.announce(2, second);
            CHECK(plant.sinks() == Sinks{1});
        }
    }
    SUBCASE("sent to each SAP group, 2 s apart") {
        for (int second = 0; second < 6000; second += 300) {
            for (const int copy : {0, 2}) plant.announce(1, second + copy);
            for (const int copy : {150, 152}) plant.announce(2, second + copy);
            CHECK(plant.sinks() == Sinks{1});
        }
    }
}

TEST_CASE("A Source That Changes Its Channel Count Leaves The Sink As It Is") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    SDPSession session = createTestSDP("Mix", 5004, 2, 48000);
    REQUIRE_FALSE(fixture.manager.addStream(session).isNull());
    session.numChannels = 4;
    for (int announcement = 0; announcement < 2; ++announcement) {
        CHECK(follow(fixture,session) == 0);
        CHECK(fixture.manager.getReceiveSessions().front().numChannels == 2);
    }
}

TEST_CASE("A Transmit Stream Is Not A Sink") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    const StreamID id =
        fixture.manager.createTxStream("Sender", "239.69.6.4", 5004, 2, createTestMapping(2, 0));
    REQUIRE_FALSE(id.isNull());
    CHECK_FALSE(fixture.manager.repointReceiveStream(id, createTestSDP("Sender", 5004, 2, 48000)));
    CHECK_FALSE(fixture.manager.repointReceiveStream(StreamID::generate(), createTestSDP()));
}
