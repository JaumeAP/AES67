//
// TestSinkRepoint.cpp
// AES67 macOS Driver
//
// A receive stream that is moved to another transport while it exists, by its
// source's announcement or by a controller: which one moves, and what it keeps.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/ConnectionAPIServer.h"
#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/StreamManager.h"
#include "support/ConfigFile.h"
#include "support/ManagerFixture.h"
#include "support/SdpFixture.h"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <map>
#include <string>
#include <vector>

using namespace AES67;
using AES67::TestSupport::ConfigFile;
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;
using AES67::TestSupport::ManagerFixture;

namespace {

/// Has a UDP port to itself for as long as it exists, if nobody else had it.
class PortHolder {
public:
    explicit PortHolder(uint16_t port) : socket_(::socket(AF_INET, SOCK_DGRAM, 0)) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port = htons(port);
        holds_ = ::bind(socket_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    }
    ~PortHolder() { ::close(socket_); }
    PortHolder(const PortHolder&) = delete;
    PortHolder& operator=(const PortHolder&) = delete;

    bool holds() const { return holds_; }

private:
    int socket_;
    bool holds_ = false;
};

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
    REQUIRE(StreamConfigManager().saveConfig({config}));

    // As a version without the list of filters wrote it.
    std::string text = file.text();
    const std::string field = "\"sourceFilters\": [],";
    REQUIRE(text.find(field) != std::string::npos);
    text.erase(text.find(field), field.size());
    file.write(text);

    ManagerFixture restored;
    REQUIRE(restored.manager.loadSavedStreams());
    REQUIRE(restored.manager.getActiveStreams().size() == 1);
    const StreamID id = restored.manager.getActiveStreams().front().id;

    // Nothing moved: the source only says now what its filter is.
    SDPSession announced = saved;
    announced.hearOnly("192.168.1.50");
    CHECK(restored.manager.updateReceiveStreamsFromAnnouncement(announced) == 1);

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

TEST_CASE("A Sink That Cannot Move Stays Where It Was") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    constexpr uint16_t port = 35004;
    SDPSession session = createTestSDP("Stays", port, 2, 48000);
    session.connectionAddress = "239.69.6.1";
    const StreamID id = fixture.manager.addStream(session);
    REQUIRE_FALSE(id.isNull());

    // Whether something receives on the port: a socket that does not share it
    // cannot have it then.
    const auto isHeard = [] { return !PortHolder(port).holds(); };
    CHECK_FALSE(isHeard());
    fixture.manager.setIOActive(true);
    if (!isHeard()) {
        MESSAGE("SKIP: no multicast group can be joined here");
        return;
    }

    // A port some other program has to itself.
    const PortHolder other(port + 2);
    REQUIRE(other.holds());
    SDPSession nowhere = session;
    nowhere.port = port + 2;
    nowhere.connectionAddress = "239.69.6.9";
    SDPSession wider = session;
    wider.connectionAddress = "239.69.6.2";
    wider.numChannels = 4;
    SDPSession faster = session;
    faster.sampleRate = 96000;
    for (const SDPSession& wanted : {nowhere, wider, faster}) {
        CAPTURE(wanted.connectionAddress);
        CAPTURE(wanted.sampleRate);
        CHECK_FALSE(fixture.manager.repointReceiveStream(id, wanted));
        REQUIRE(fixture.manager.getReceiveSessions().size() == 1);
        CHECK(fixture.manager.getReceiveSessions().front().connectionAddress == "239.69.6.1");
        CHECK(fixture.manager.getStreamInfo(id)->sampleRate == 48000);
        CHECK(isHeard());
    }

    // And one that can move does, and goes on being heard.
    SDPSession elsewhere = session;
    elsewhere.connectionAddress = "239.69.6.3";
    CHECK(fixture.manager.repointReceiveStream(id, elsewhere));
    CHECK(fixture.manager.getStreamInfo(id)->multicast.ip == "239.69.6.3");
    CHECK(isHeard());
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
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 0);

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
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 0);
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
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(session) == 0);
    SDPSession moved = session;
    moved.setDestination("239.69.7.2");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 1);
    CHECK(listensAt() == "239.69.7.2");
    moved.sessionName = " ";   // the other way to write no name
    moved.setDestination("239.69.7.3");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 1);
    CHECK(listensAt() == "239.69.7.3");

    // Another nameless session, by any part of what identifies one.
    for (const int part : {0, 1, 2}) {
        SDPSession other = moved;
        other.setDestination("239.69.7.4");
        if (part == 0) other.sessionID = 8;
        if (part == 1) other.originUsername = "studio";
        if (part == 2) other.originAddress = "192.168.1.101";
        CAPTURE(part);
        CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(other) == 0);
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
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 0);
    patched.sessionName = "-";
    patched.setDestination("239.69.7.7");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(patched) == 1);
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
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(main) == 0);
    spare.connectionAddress = "239.69.6.3";
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(spare) == 1);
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
        const StreamID id = fixture.manager.addStream(first);
        REQUIRE_FALSE(id.isNull());
        REQUIRE(fixture.manager.repointReceiveStream(id, second));
        CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(first) == 0);
        second.connectionAddress = "239.69.6.3";
        CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(second) == 1);
        CHECK(fixture.manager.getStreamInfo(id)->multicast.ip == "239.69.6.3");
        CHECK(fixture.manager.getStreamInfo(id)->name == "Stream 1");
    }

    // And after a restart.
    ManagerFixture restored;
    REQUIRE(restored.manager.loadSavedStreams());
    CHECK(restored.manager.updateReceiveStreamsFromAnnouncement(first) == 0);
    second.connectionAddress = "239.69.6.4";
    CHECK(restored.manager.updateReceiveStreamsFromAnnouncement(second) == 1);

    // Pointed back at the one it is called after, it is that one's again.
    const StreamID id = restored.manager.getActiveStreams().front().id;
    REQUIRE(restored.manager.repointReceiveStream(id, first));
    CHECK(restored.manager.updateReceiveStreamsFromAnnouncement(second) == 0);
    first.connectionAddress = "239.69.6.5";
    CHECK(restored.manager.updateReceiveStreamsFromAnnouncement(first) == 1);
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
        const StreamID id = fixture.manager.addStream(announced);
        REQUIRE_FALSE(id.isNull());
        SDPSession wanted = announced;
        ConnectionPatch patch;
        patch.sourceAddress = "192.168.1.61";
        patchAddresses(wanted, patch);
        REQUIRE(fixture.manager.repointReceiveStream(id, wanted));
        CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(announced) == 0);
        CHECK(source(fixture) == "192.168.1.61");
    }
    ManagerFixture restored;
    REQUIRE(restored.manager.loadSavedStreams());
    CHECK(restored.manager.updateReceiveStreamsFromAnnouncement(announced) == 0);
    announced.setDestination("239.69.6.2");
    CHECK(restored.manager.updateReceiveStreamsFromAnnouncement(announced) == 1);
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
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(session) == 2);
    CHECK(moved == std::vector<int>{2, 2});
}

TEST_CASE("A Source That Changes Its Channel Count Leaves The Sink As It Is") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    SDPSession session = createTestSDP("Mix", 5004, 2, 48000);
    REQUIRE_FALSE(fixture.manager.addStream(session).isNull());
    session.numChannels = 4;
    for (int announcement = 0; announcement < 2; ++announcement) {
        CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(session) == 0);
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
