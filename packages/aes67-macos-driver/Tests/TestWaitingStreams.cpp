//
// TestWaitingStreams.cpp
// AES67 macOS Driver
//
// An installation that requires the PTP lock: a stream that comes before it is
// kept, silent, and starts when the clock of its domain locks. The clocks lock
// here when the test says so.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/StreamManager.h"
#include "support/ConfigFile.h"
#include "support/PTPServiceFixture.h"
#include "support/PortHolder.h"
#include "support/RingBuffers.h"
#include "support/SdpFixture.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <set>
#include <thread>

using namespace AES67;
using AES67::TestSupport::ConfigFile;
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;
using AES67::TestSupport::PortHolder;
using AES67::TestSupport::waitFor;
using namespace std::chrono_literals;

namespace {

/// Clocks that run when they are started and lock when they are told to.
class FakeClocks {
public:
    DomainClocks clocks() {
        return {[this](int domain) {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    running_.insert(domain);
                    ++starts_;
                },
                [this](int domain) {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    running_.erase(domain);
                    locked_.erase(domain);
                },
                [this](int domain) {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    return locked_.count(domain) != 0;
                }};
    }
    /// As the real one: a clock that does not run never locks.
    void lock(int domain) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (running_.count(domain) != 0) locked_.insert(domain);
    }
    void unlock(int domain) {
        const std::lock_guard<std::mutex> lock(mutex_);
        locked_.erase(domain);
    }
    std::set<int> running() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return running_;
    }
    int starts() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return starts_;
    }

private:
    mutable std::mutex mutex_;
    std::set<int> running_;
    std::set<int> locked_;
    int starts_{0};
};

struct Installation {
    FakeClocks clocks;
    StreamManager::DeviceChannelBuffers in = makeRings(64);
    StreamManager::DeviceChannelBuffers out = makeRings(64);
    StreamManager manager{in, out, clocks.clocks()};

    Installation() {
        manager.setAutoSave(false);
        // Most profiles take streams of domain 0 only.
        manager.setCompatibilityProfile(CompatibilityProfileKind::RAVENNA);
        manager.setRequirePTPLock(true);
        manager.setPTPEnabled(true);
    }

    bool waits(const StreamID& id) const { return manager.getStreamInfo(id)->waitingForLock; }
    bool startsSoon(const StreamID& id) const {
        return waitFor([&] { return !waits(id); }, 5s);
    }
};

/// Longer than the locks are looked at apart.
constexpr auto kAWhile = 500ms;

SDPSession sessionIn(int domain, const std::string& name = "Mix") {
    SDPSession sdp = createTestSDP(name, 5004, 2, 48000);
    sdp.connectionAddress = "239.69.4.1";
    sdp.ptpDomain = domain;
    return sdp;
}

/// A port nobody has just now.
uint16_t freePort() { return PortHolder(0).port(); }

/// Whether somebody has it: a socket that does not share it cannot, then.
bool isTaken(uint16_t port) { return !PortHolder(port).holds(); }

} // namespace

TEST_CASE("The First Stream Of A Domain Starts Its Clock And Then Itself") {
    // It used to be refused for want of the lock, and the clock was started by
    // the first stream that was not.
    Installation mac;
    const StreamID id = mac.manager.addStream(sessionIn(3));
    REQUIRE_FALSE(id.isNull());
    CHECK(mac.waits(id));
    CHECK(mac.clocks.running() == std::set<int>{3});
    CHECK(mac.manager.getActiveStreams().size() == 1);
    CHECK(mac.manager.getReceiveSessions().size() == 1);   // what IS-05 lists

    std::this_thread::sleep_for(kAWhile);
    CHECK(mac.waits(id));

    mac.clocks.lock(3);
    CHECK(mac.startsSoon(id));

    // The next one on that clock has nothing to wait for.
    CHECK_FALSE(mac.waits(mac.manager.addStream(sessionIn(3, "Second"))));
    CHECK(mac.clocks.starts() == 1);
}

TEST_CASE("Whoever Watches The Streams Is Told That One Has Started") {
    Installation mac;
    std::atomic<int> told{0};
    mac.manager.setStreamStatusCallback([&](const StreamInfo& info) {
        // With no lock held: it may ask.
        if (!info.waitingForLock && !mac.waits(info.id)) ++told;
    });
    REQUIRE_FALSE(mac.manager.addStream(sessionIn(0)).isNull());
    mac.clocks.lock(0);
    CHECK(waitFor([&] { return told == 1; }, 5s));

    mac.manager.stopLockWatch();
    const StreamID late = mac.manager.addStream(sessionIn(1, "Late"));
    mac.clocks.lock(1);
    std::this_thread::sleep_for(kAWhile);
    CHECK(mac.waits(late));
    CHECK(told == 1);
}

TEST_CASE("A Sender That Waits Sends Nothing, With Audio Running Before Or After") {
    for (const bool audioFirst : {true, false}) {
        CAPTURE(audioFirst);
        Installation mac;
        const uint16_t port = freePort();
        REQUIRE(port != 0);
        if (audioFirst) mac.manager.setIOActive(true);
        const StreamID id = mac.manager.createTxStream("Sender", "239.69.4.2", 5004, 2,
                                                       createTestMapping(2, 0), port);
        REQUIRE_FALSE(id.isNull());
        mac.manager.setIOActive(true);
        CHECK(mac.waits(id));
        CHECK_FALSE(isTaken(port));
        CHECK(mac.manager.getTransmitSessions().size() == 1);

        const int domain = mac.manager.getTransmitSessions().front().ptpDomain;
        mac.clocks.lock(domain);
        CHECK(waitFor([&] { return isTaken(port); }, 5s));
        CHECK_FALSE(mac.waits(id));

        // Without the lock it goes on, and through a pause of the audio too.
        mac.clocks.unlock(domain);
        std::this_thread::sleep_for(kAWhile);
        CHECK(isTaken(port));
        mac.manager.setIOActive(false);
        CHECK_FALSE(isTaken(port));
        mac.manager.setIOActive(true);
        CHECK(isTaken(port));
        CHECK_FALSE(mac.waits(id));
    }
}

TEST_CASE("A Lock That Comes While No Audio Runs Lets The Stream Start With It") {
    Installation mac;
    const uint16_t port = freePort();
    const StreamID id = mac.manager.createTxStream("Sender", "239.69.4.2", 5004, 2,
                                                   createTestMapping(2, 0), port);
    REQUIRE_FALSE(id.isNull());
    mac.clocks.lock(mac.manager.getTransmitSessions().front().ptpDomain);
    CHECK(mac.startsSoon(id));
    CHECK_FALSE(isTaken(port));
    mac.manager.setIOActive(true);
    CHECK(isTaken(port));
}

TEST_CASE("A Stream That Waits Is Removed With Its Clock") {
    Installation mac;
    const StreamID first = mac.manager.addStream(sessionIn(3));
    const StreamID second = mac.manager.addStream(sessionIn(3, "Second"));
    const size_t channels = mac.manager.getAvailableChannelCount();

    CHECK(mac.manager.removeStream(first));
    CHECK(mac.clocks.running() == std::set<int>{3});   // the other needs it
    CHECK(mac.manager.getAvailableChannelCount() == channels + 2);

    CHECK(mac.manager.removeStream(second));
    CHECK(mac.clocks.running().empty());
    mac.clocks.lock(3);
    std::this_thread::sleep_for(kAWhile);
    CHECK(mac.manager.getStreamCount() == 0);

    // A running one takes its clock with it too.
    const StreamID third = mac.manager.addStream(sessionIn(3, "Third"));
    mac.clocks.lock(3);
    REQUIRE(mac.startsSoon(third));
    mac.manager.removeAllStreams();
    CHECK(mac.clocks.running().empty());
}

TEST_CASE("A Stream That Waits Can Be Pointed Elsewhere") {
    Installation mac;
    mac.manager.setIOActive(true);
    SDPSession here = sessionIn(0);
    here.port = freePort();
    const StreamID id = mac.manager.addStream(here);
    REQUIRE_FALSE(id.isNull());

    SDPSession there = here;
    there.connectionAddress = "239.69.4.9";
    there.port = freePort();
    there.ptpDomain = 5;
    REQUIRE(mac.manager.repointReceiveStream(id, there));
    CHECK(mac.manager.getStreamInfo(id)->multicast.ip == "239.69.4.9");
    CHECK(mac.waits(id));
    CHECK(mac.clocks.running() == std::set<int>{5});
    CHECK_FALSE(isTaken(here.port));
    CHECK_FALSE(isTaken(there.port));

    mac.clocks.lock(5);
    REQUIRE(mac.startsSoon(id));
    if (!isTaken(there.port)) {
        MESSAGE("SKIP: no multicast group can be joined here");
        return;
    }
    CHECK_FALSE(isTaken(here.port));

    // Once it has its audio it keeps it on that clock, locked or not.
    mac.clocks.unlock(5);
    SDPSession again = there;
    again.connectionAddress = "239.69.4.10";
    REQUIRE(mac.manager.repointReceiveStream(id, again));
    CHECK_FALSE(mac.waits(id));
    CHECK(isTaken(again.port));

    // On another clock it waits like a new one.
    REQUIRE(mac.manager.repointReceiveStream(id, here));
    CHECK(mac.waits(id));
    CHECK(mac.clocks.running() == std::set<int>{0});
    CHECK_FALSE(isTaken(again.port));
    mac.clocks.lock(0);
    REQUIRE(mac.startsSoon(id));
    CHECK(isTaken(here.port));
}

TEST_CASE("A Clock Is Held Over A Stream That Is Made Again") {
    Installation mac;
    const StreamID id = mac.manager.addStream(sessionIn(0));
    mac.clocks.lock(0);
    REQUIRE(mac.startsSoon(id));
    {
        const auto held = mac.manager.holdClocks();
        mac.manager.removeStream(id);
        CHECK_FALSE(mac.waits(mac.manager.addStream(sessionIn(0, "Again"))));
    }
    CHECK(mac.clocks.starts() == 1);
    {
        const auto held = mac.manager.holdClocks();
        mac.manager.removeAllStreams();
        CHECK(mac.clocks.running() == std::set<int>{0});
    }
    CHECK(mac.clocks.running().empty());
}

TEST_CASE("A Lock That Is No Longer Required Is Not Waited For") {
    Installation mac;
    const StreamID id = mac.manager.addStream(sessionIn(0));
    REQUIRE(mac.waits(id));
    mac.manager.setRequirePTPLock(false);
    CHECK(mac.startsSoon(id));
}

TEST_CASE("Saved Streams Wait After A Restart As Well") {
    const ConfigFile file("waiting");
    ChannelMapping sending = createTestMapping(2, 2);
    PersistedStreamConfig sender = StreamConfigManager::createConfig(sessionIn(0, "Out"), sending);
    sender.isTransmit = true;
    REQUIRE(StreamConfigManager().saveConfig(
        {StreamConfigManager::createConfig(sessionIn(4, "In"), createTestMapping(2, 0)), sender}));

    Installation mac;
    REQUIRE(mac.manager.loadSavedStreams());
    CHECK(mac.manager.getUnloadedStreams().empty());
    CHECK(mac.clocks.running() == std::set<int>{0, 4});
    REQUIRE(mac.manager.getActiveStreams().size() == 2);
    for (const StreamInfo& info : mac.manager.getActiveStreams()) CHECK(info.waitingForLock);

    // Each for its own clock.
    mac.clocks.lock(0);
    CHECK(mac.startsSoon(sending.streamID));
    for (const StreamInfo& info : mac.manager.getActiveStreams()) {
        CHECK(info.waitingForLock == (info.name == "In"));
    }

    // And one that waits is saved as any other.
    REQUIRE(mac.manager.saveAllStreams());
    CHECK(StreamConfigManager().loadConfig()->size() == 2);
}

TEST_CASE("The Manager Can Go While Its Streams Start") {
    // The clock is not locked for the stream that asks first, and is when it is
    // looked at again, which is at once: the manager goes at about that time.
    auto in = makeRings(64);
    auto out = makeRings(64);
    std::atomic<int> told{0};
    for (int time = 0; time < 100; ++time) {
        std::atomic<bool> asked{false};
        StreamManager manager(in, out, {[](int) {}, [](int) {},
                                        [&asked](int) { return asked.exchange(true); }});
        manager.setAutoSave(false);
        manager.setRequirePTPLock(true);
        manager.setPTPEnabled(true);
        manager.setStreamStatusCallback([&told](const StreamInfo&) { ++told; });
        REQUIRE_FALSE(manager.addStream(sessionIn(0)).isNull());
        std::this_thread::sleep_for(std::chrono::microseconds(10 * time));
    }
    CHECK(told <= 100);
}
