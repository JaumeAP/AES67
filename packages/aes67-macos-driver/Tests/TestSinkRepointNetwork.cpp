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
using AES67::TestSupport::mixSession;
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

AnnouncedSession announcedNow(const SDPSession& session) {
    return {session, std::chrono::steady_clock::now()};
}

/// A manager whose sinks take the first "Mix", on the loopback.
struct LoopbackManager : ManagerFixture {
    explicit LoopbackManager(int sinks) {
        std::vector<PersistedStreamConfig> saved;
        for (int sink = 0; sink < sinks; ++sink) {
            saved.push_back(StreamConfigManager::createConfig(
                mixSession(1, kMixPort), createTestMapping(2, static_cast<uint16_t>(2 * sink))));
            saved.back().networkInterface = "lo0";
        }
        REQUIRE(StreamConfigManager().saveConfig(saved));
        manager.setAutoSave(false);
        manager.setInterfaceResolver([this](const std::string&) {
            ++tries;
            return "127.0.0.1";
        });
        REQUIRE(manager.loadSavedStreams());
        REQUIRE(manager.getActiveStreams().size() == static_cast<size_t>(sinks));
        tries = 0;
    }

    int tries{0};  ///< to move a sink, as far as the interface it listens on
};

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
    LoopbackManager fixture(1);
    const StreamID sink = fixture.manager.getActiveStreams().front().id;
    std::vector<AnnouncedSession> announced;
    // What the driver does each second, and as long as that says.
    const auto movesWithin = [&](std::chrono::milliseconds patience) {
        const auto until = std::chrono::steady_clock::now() + patience;
        while (std::chrono::steady_clock::now() < until) {
            if (fixture.manager.followAnnounced(announced) > 0) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        return false;
    };

    FirstSender sender;
    fixture.manager.setIOActive(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    // The first session heard is another one, and its own comes later.
    announced = {announcedNow(mixSession(2, kMixPort))};
    CHECK(fixture.manager.followAnnounced(announced) == 0);
    announced.push_back(announcedNow(mixSession(1, kMixPort)));
    CHECK_FALSE(movesWithin(std::chrono::seconds(1)));

    // Restarted with another id: the packets stop and then it is announced.
    sender.stop();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    announced[0] = announcedNow(mixSession(2, kMixPort));
    CHECK_FALSE(movesWithin(kSinkSilentAfter - std::chrono::seconds(2)));
    CHECK(movesWithin(std::chrono::seconds(5)));
    CHECK(fixture.manager.getStreamInfo(sink)->multicast.ip == "239.69.6.2");

    // Silent there too, it does not go back to the one it left silent before
    // five minutes have passed.
    std::this_thread::sleep_for(kSinkSilentAfter + std::chrono::milliseconds(100));
    const auto now = std::chrono::steady_clock::now();
    const std::vector<AnnouncedSession> both{
        {mixSession(1, kMixPort), now + std::chrono::seconds(1)},
        {mixSession(2, kMixPort), now + std::chrono::seconds(1)}};
    CHECK(fixture.manager.followAnnounced(both, now + std::chrono::seconds(10)) == 0);
    CHECK(fixture.manager.followAnnounced(both, now + std::chrono::seconds(80)) == 0);
    CHECK(fixture.manager.followAnnounced(both, now + std::chrono::seconds(310)) == 1);
}

TEST_CASE("A Move That Was Refused Is Tried Again When Something Is New, Or A Minute Later") {
    if (TestSupport::noMulticast()) return;
    const ConfigFile file("refused");
    LoopbackManager fixture(1);
    StreamManager& manager = fixture.manager;
    manager.setIOActive(true);
    const PortHolder taken(0);
    const PortHolder alsoTaken(0);
    REQUIRE(taken.holds());
    REQUIRE(alsoTaken.holds());
    // Its session goes to a port that another program has. Beside it there is
    // one of the same host that no sink takes, which changes nothing.
    SDPSession moved = mixSession(1, taken.port());
    SDPSession other = createTestSDP("Other", 5004, 2, 48000);
    other.originAddress = moved.originAddress;
    const auto now = std::chrono::steady_clock::now();
    const auto follow = [&](int second) {
        return manager.followAnnounced({{moved, now}, {other, now}},
                                       now + std::chrono::seconds(second));
    };
    for (int second = 0; second < 60; ++second) CHECK(follow(second) == 0);
    CHECK(fixture.tries == 1);
    SUBCASE("a minute") {
        CHECK(follow(60) == 0);
        CHECK(fixture.tries == 2);
        CHECK(follow(119) == 0);
        CHECK(fixture.tries == 2);
    }
    SUBCASE("another description, and then the first one within its minute") {
        const SDPSession first = moved;
        moved.port = alsoTaken.port();
        for (int second = 50; second < 55; ++second) CHECK(follow(second) == 0);
        CHECK(fixture.tries == 2);
        moved = first;
        CHECK(follow(55) == 0);
        CHECK(fixture.tries == 2);
    }
    SUBCASE("a change on this side") {
        SUBCASE("of a clock") { manager.setIgnoreRefClockMismatch(true); }
        SUBCASE("of whether one is needed") { manager.setRequirePTPLock(false); }
        SUBCASE("of the profile") {
            manager.setCompatibilityProfile(CompatibilityProfileKind::AES67);
        }
        SUBCASE("of the rate") { REQUIRE(manager.setDeviceSampleRate(48000)); }
        SUBCASE("of the device's use") {
            manager.setIOActive(false);
            manager.setIOActive(true);
        }
        SUBCASE("of another stream") {
            const StreamID gone = manager.addStream(other);
            REQUIRE_FALSE(gone.isNull());
            REQUIRE(manager.removeStream(gone));
        }
        CHECK(follow(59) == 0);
        CHECK(fixture.tries == 2);
        CHECK(follow(59) == 0);
        CHECK(fixture.tries == 2);
    }
}
