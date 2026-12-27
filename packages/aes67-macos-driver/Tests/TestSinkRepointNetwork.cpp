//
// TestSinkRepointNetwork.cpp
// AES67 macOS Driver
//
// A receive stream that is moved while it is listening, which joins real
// multicast groups. What needs no socket is in TestSinkRepoint.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamManager.h"
#include "support/ManagerFixture.h"
#include "support/PortHolder.h"
#include "support/SdpFixture.h"

using namespace AES67;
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
