//
// TestSinkRepointNetwork.cpp
// AES67 macOS Driver
//
// A receive stream that is moved while it is listening, which joins real
// multicast groups. What needs no socket is in TestSinkRepoint.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/FollowAnnounced.h"
#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/StreamManager.h"
#include "support/ConfigFile.h"
#include "support/LoopbackMulticast.h"
#include "support/ManagerFixture.h"
#include "support/PortHolder.h"
#include "support/SdpFixture.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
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
    REQUIRE(fixture.manager.loadSavedStreams());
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

namespace {

constexpr uint16_t kMixPort = 35008;

/// The n-th session called "Mix" of one host, at 239.69.6.<n>.
SDPSession mix(int session) {
    SDPSession made = createTestSDP("Mix", kMixPort, 2, 48000);
    made.originAddress = "192.168.1.50";
    made.sessionID = static_cast<uint64_t>(100 + session);
    made.connectionAddress = "239.69.6." + std::to_string(session);
    return made;
}

SAPAnnouncement announcedNow(int session) {
    SAPAnnouncement heard;
    heard.sessionDescription = SDPParser::generate(mix(session));
    heard.sessionName = "Mix";
    heard.sourceAddress = "192.168.1.50";
    heard.lastSeen = std::chrono::steady_clock::now();
    return heard;
}

/// Sends the first session's packets, one a millisecond more or less, for as
/// long as it exists.
class FirstSender {
public:
    ~FirstSender() { stop(); }
    void stop() {
        sends_ = false;
        if (thread_.joinable()) thread_.join();
    }

private:
    std::atomic<bool> sends_{true};
    std::thread thread_{[this] {
        for (uint32_t number = 0; sends_; ++number) {
            const uint32_t time = number * 48;
            std::string packet{'\x80', 97};
            for (const int shift : {8, 0}) packet += static_cast<char>(number >> shift);
            for (const int shift : {24, 16, 8, 0}) packet += static_cast<char>(time >> shift);
            packet += std::string("SSRC") + std::string(48 * 2 * 3, '\0');
            TestSupport::sendToGroup(0xEF450601, kMixPort, packet);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }};
};

} // namespace

TEST_CASE("A Sink That Listens Leaves Its Session When The Packets Stop, And Once") {
    if (TestSupport::noMulticast()) return;
    const ConfigFile file("silent");
    std::vector<PersistedStreamConfig> saved;
    for (const uint16_t channel : {uint16_t{0}, uint16_t{2}}) {
        saved.push_back(StreamConfigManager::createConfig(mix(1), createTestMapping(2, channel)));
        saved.back().networkInterface = "lo0";
    }
    REQUIRE(StreamConfigManager().saveConfig(saved));
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    fixture.manager.setInterfaceResolver([](const std::string&) { return "127.0.0.1"; });
    REQUIRE(fixture.manager.loadSavedStreams());
    REQUIRE(fixture.manager.getActiveStreams().size() == 2);
    const StreamID sink = fixture.manager.getActiveStreams()[0].id;
    const StreamID pointed = fixture.manager.getActiveStreams()[1].id;
    const auto takes = [&](const StreamID& id) {
        return fixture.manager.getStreamInfo(id)->multicast.ip;
    };
    std::vector<SAPAnnouncement> announced;
    // What the driver does each second, and as long as that says.
    const auto movesWithin = [&](std::chrono::milliseconds patience) {
        const auto until = std::chrono::steady_clock::now() + patience;
        while (std::chrono::steady_clock::now() < until) {
            if (followForSilentStreams(fixture.manager, announced) > 0) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return false;
    };

    FirstSender sender;
    fixture.manager.setIOActive(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    // The first session heard is another one, and its own comes later.
    announced = {announcedNow(3), announcedNow(2)};
    CHECK(followAnnouncement(fixture.manager, announced[1], announced) == 0);
    CHECK(takes(pointed) == "239.69.6.1");
    // Somebody points the other sink at the third, which sends nothing.
    REQUIRE(fixture.manager.repointReceiveStream(pointed, mix(3)));
    announced.push_back(announcedNow(1));
    CHECK(followAnnouncement(fixture.manager, announced[2], announced) == 0);
    CHECK_FALSE(movesWithin(kSinkSilentAfter + std::chrono::seconds(1)));
    CHECK(takes(sink) == "239.69.6.1");
    CHECK(takes(pointed) == "239.69.6.3");

    // Restarted with another id: the packets stop and then it is announced.
    sender.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    announced = {announced[2], announcedNow(3), announcedNow(2)};
    CHECK(followAnnouncement(fixture.manager, announced[2], announced) == 0);
    CHECK_FALSE(movesWithin(kSinkSilentAfter - std::chrono::seconds(2)));
    CHECK(movesWithin(std::chrono::seconds(5)));
    CHECK(takes(sink) == "239.69.6.2");

    // Nothing arrives there either, and the first one is announced as before.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    announced = {announcedNow(1), announcedNow(3), announcedNow(2)};
    CHECK_FALSE(movesWithin(kSinkSilentAfter + std::chrono::seconds(1)));
    CHECK(fixture.manager.hostsOfSilentStreams() ==
          std::vector<std::string>{"192.168.1.50", "192.168.1.50"});
    CHECK(takes(sink) == "239.69.6.2");
    CHECK(takes(pointed) == "239.69.6.3");

    // One that could not be moved is not tried again every second.
    SDPSession wider = mix(3);
    wider.numChannels = 4;
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(wider, {mix(1), mix(2)}) == 0);
    CHECK(fixture.manager.hostsOfSilentStreams().size() == 1);
}
