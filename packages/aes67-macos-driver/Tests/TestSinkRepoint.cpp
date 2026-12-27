//
// TestSinkRepoint.cpp
// AES67 macOS Driver
//
// A receive stream that is moved to another transport while it exists, by its
// source's announcement or by a controller: which one moves, and what it keeps.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/StreamManager.h"
#include "support/ConfigFile.h"
#include "support/ManagerFixture.h"
#include "support/SdpFixture.h"

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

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

TEST_CASE("A Transmit Stream Is Not A Sink") {
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    const StreamID id =
        fixture.manager.createTxStream("Sender", "239.69.6.4", 5004, 2, createTestMapping(2, 0));
    REQUIRE_FALSE(id.isNull());
    CHECK_FALSE(fixture.manager.repointReceiveStream(id, createTestSDP("Sender", 5004, 2, 48000)));
    CHECK_FALSE(fixture.manager.repointReceiveStream(StreamID::generate(), createTestSDP()));
}
