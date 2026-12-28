//
// TestSinkRepointNetwork.cpp
// AES67 macOS Driver
//
// A receive stream that is moved while it is listening, which joins real
// multicast groups. What needs no socket is in TestSinkRepoint.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/StreamManager.h"
#include "support/ConfigFile.h"
#include "support/ManagerFixture.h"
#include "support/PortHolder.h"
#include "support/SdpFixture.h"

#include <string>
#include <vector>

using namespace AES67;
using AES67::TestSupport::ConfigFile;
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;
using AES67::TestSupport::ManagerFixture;
using AES67::TestSupport::PortHolder;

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

    const PortHolder other(0);
    REQUIRE(other.holds());
    SDPSession nowhere = session;
    nowhere.port = other.port();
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

TEST_CASE("A Sink That Moves Asks For The Address Of Its Interface Again") {
    const ConfigFile file("interface");
    SDPSession session = createTestSDP("Loopback", 35006, 2, 48000);
    session.connectionAddress = "239.69.6.1";
    PersistedStreamConfig config =
        StreamConfigManager::createConfig(session, createTestMapping(2, 0));
    config.networkInterface = "lo0";
    REQUIRE(StreamConfigManager().saveConfig({config}));

    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    std::string address = "192.0.2.1";   // RFC 5737: nobody's
    std::vector<std::string> asked;
    fixture.manager.setInterfaceResolver([&](const std::string& name) {
        asked.push_back(name);
        return address;
    });
    REQUIRE(fixture.manager.loadSavedStreams() == SavedStatus::Read);
    fixture.manager.setIOActive(true);
    if (PortHolder(35006).holds()) {
        MESSAGE("SKIP: no multicast group can be joined on the loopback here");
        return;
    }

    // No group can be joined on an address this host does not have, so the
    // sink moves only when the one it was given is another.
    const StreamID id = fixture.manager.getActiveStreams().front().id;
    SDPSession moved = session;
    moved.connectionAddress = "239.69.6.2";
    CHECK_FALSE(fixture.manager.repointReceiveStream(id, moved));
    address = "127.0.0.1";
    CHECK(fixture.manager.repointReceiveStream(id, moved));
    CHECK(asked == std::vector<std::string>{"lo0", "lo0"});
}
