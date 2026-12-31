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
#include "support/PortHolder.h"
#include "support/RingBuffers.h"
#include "support/SdpFixture.h"
#include "support/StillClocks.h"
#include "support/WaitFor.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <thread>

using namespace AES67;
using AES67::TestSupport::ConfigFile;
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;
using AES67::TestSupport::freePort;
using AES67::TestSupport::PortHolder;
using AES67::TestSupport::StillClocks;
using AES67::TestSupport::waitFor;
using namespace std::chrono_literals;

namespace {

/// Clocks that run when they are started and lock when they are told to.
class FakeClocks : public DomainClocks {
public:
    void start(int domain, PTPRoleConstraint) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        running_.insert(domain);
        ++starts_;
    }
    void stop(int domain) override {
        const std::lock_guard<std::mutex> lock(mutex_);
        running_.erase(domain);
        locked_.erase(domain);
    }
    PTPDiagnostics diagnostics(int domain) const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        PTPDiagnostics of;
        of.isLocked = locked_.count(domain) != 0;
        if (of.isLocked) of.masterClockID = "00:1d:c1:ff:fe:12:34:56";
        return of;
    }
    std::optional<uint64_t> lockedTime(int domain) const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        askedForTime_.insert(domain);
        const bool here = brokenFor_ == std::thread::id{} ||
                          brokenFor_ == std::this_thread::get_id();
        if (broken_ && here) throw std::runtime_error("no time");
        return std::nullopt;
    }
    /// Asked for the time they throw, and a sender asks as it starts. One that
    /// runs asks from its own thread too: then only this thread may see them
    /// broken, `here`.
    void breakThem(bool broken, std::thread::id here = {}) {
        const std::lock_guard<std::mutex> lock(mutex_);
        broken_ = broken;
        brokenFor_ = here;
    }
    std::set<int> askedForTime() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return askedForTime_;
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
    mutable std::set<int> askedForTime_;
    int starts_{0};
    bool broken_{false};
    std::thread::id brokenFor_;
};

/// How often the locks are looked at here, and how long is much longer.
constexpr auto kLockCheck = 20ms;
constexpr auto kAWhile = 10 * kLockCheck;

struct Installation {
    FakeClocks clocks;
    StreamManager::DeviceChannelBuffers in = makeRings(64);
    StreamManager::DeviceChannelBuffers out = makeRings(64);
    StreamManager manager{in, out, clocks, std::make_unique<StreamConfigManager>(),
                          kLockCheck};

    Installation() {
        manager.setAutoSave(false);
        // Most profiles take streams of domain 0 only.
        manager.setCompatibilityProfile(CompatibilityProfileKind::RAVENNA);
        manager.setRequirePTPLock(true);
        manager.setPTPEnabled(true);
    }

    StreamState state(const StreamID& id) const { return manager.getStreamInfo(id)->state; }
    bool waits(const StreamID& id) const { return state(id) == StreamState::WaitingForLock; }
    bool startsSoon(const StreamID& id) const {
        return waitFor([&] { return !waits(id); }, 5s);
    }
};

SDPSession sessionIn(int domain, const std::string& name = "Mix") {
    SDPSession sdp = createTestSDP(name, 5004, 2, 48000);
    sdp.connectionAddress = "239.69.4.1";
    sdp.ptpDomain = domain;
    return sdp;
}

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
        if (info.state == StreamState::Idle && !mac.waits(info.id)) ++told;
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

TEST_CASE("Who Watches Can Be Changed While A Stream Starts") {
    // The device sets its callbacks when the saved streams wait already. What
    // this is about shows under ThreadSanitizer.
    Installation mac;
    std::atomic<int> told{0};
    const auto watch = [&] {
        mac.manager.setStreamStatusCallback([&told](const StreamInfo&) { ++told; });
    };
    const StreamID id = mac.manager.addStream(sessionIn(0));
    REQUIRE(mac.waits(id));
    watch();
    mac.clocks.lock(0);
    CHECK(waitFor([&] {
        for (int time = 0; time < 1000; ++time) watch();
        return told == 1;
    }, 5s));
}

namespace {

// freePort() only proves the port was free a moment ago: another program on the
// Mac can take it after the lock, just before the sender binds it, and then the
// sender does not start. That try is dropped and a fresh port is taken. A program
// that holds the port before the lock is not retried: the check before the lock
// fails, as it does for a sender that binds early. A sender that never starts
// fails the last try too.
constexpr int kSenderAttempts = 3;

// One try of the sender case on this port. The checks before the lock are recorded
// on every try. Returns false when the sender did not start after the lock and this
// is not the last try; otherwise it runs the checks after the lock and returns true.
bool senderCase(bool audioFirst, uint16_t port, bool last) {
    Installation mac;
    if (audioFirst) mac.manager.setIOActive(true);
    const StreamID id = mac.manager.createTxStream("Sender", "239.69.4.2", 5004, 2,
                                                   createTestMapping(2, 0), port);
    REQUIRE_FALSE(id.isNull());
    mac.manager.setIOActive(true);
    const auto sessions = mac.manager.getTransmitSessions();
    const int domain = sessions.empty() ? 0 : sessions.front().ptpDomain;
    CHECK(mac.waits(id));
    CHECK(sessions.size() == 1);
    // Nothing may hold the port before the lock. A sender that binds early fails
    // here on every try; only the bind after the lock, below, retries.
    // Sampled across the whole window, not once at its end: a bind in the middle
    // of it would be gone by the end.
    bool heldBeforeLock = false;
    const auto windowEnd = std::chrono::steady_clock::now() + kAWhile;
    do {
        heldBeforeLock = heldBeforeLock || isTaken(port);
        std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < windowEnd);
    heldBeforeLock = heldBeforeLock || isTaken(port);   // the gap after the last sleep
    CHECK_FALSE(heldBeforeLock);

    mac.clocks.lock(domain);
    const bool started = waitFor([&] { return mac.state(id) == StreamState::Running; }, 5s);
    // Only a port that another program holds is tried again; a sender that does
    // not start on a free port fails here.
    if (!started && isTaken(port) && !last) return false;
    CHECK(started);
    CHECK(isTaken(port));

    // Without the lock it goes on, and through a pause of the audio too.
    mac.clocks.unlock(domain);
    std::this_thread::sleep_for(kAWhile);
    CHECK(isTaken(port));
    mac.manager.setIOActive(false);
    CHECK_FALSE(isTaken(port));
    CHECK(mac.state(id) == StreamState::Idle);
    mac.manager.setIOActive(true);
    CHECK(isTaken(port));
    CHECK(mac.state(id) == StreamState::Running);
    return true;
}

} // namespace

TEST_CASE("A Sender That Waits Sends Nothing, With Audio Running Before Or After") {
    for (const bool audioFirst : {true, false}) {
        CAPTURE(audioFirst);
        for (int attempt = 1; attempt <= kSenderAttempts; ++attempt) {
            const uint16_t port = freePort();
            REQUIRE(port != 0);
            if (senderCase(audioFirst, port, attempt == kSenderAttempts)) break;
            std::cerr << "TestWaitingStreams: sender not quiet or not started on port " << port
                      << ", try " << attempt << " of " << kSenderAttempts << '\n';
        }
    }
}

TEST_CASE("A Sender Says Which Grandmaster It Follows, And The Stream Does Not Keep It") {
    Installation mac;
    REQUIRE_FALSE(mac.manager.createTxStream("Sender", "239.69.4.2", 5004, 2,
                                             createTestMapping(2, 0), freePort()).isNull());
    const auto announced = [&] { return mac.manager.getTransmitSessions().front(); };
    const SDPSession before = announced();
    CHECK(SDPParser::generate(before).find("a=ts-refclk") == std::string::npos);

    mac.clocks.lock(before.ptpDomain);
    const SDPSession locked = announced();
    CHECK(SDPParser::generate(locked).find(
              "a=ts-refclk:ptp=IEEE1588-2008:00-1D-C1-FF-FE-12-34-56:" +
              std::to_string(before.ptpDomain) + "\r\n") != std::string::npos);
    CHECK(locked.sessionID == before.sessionID);
    CHECK(locked.sessionVersion > before.sessionVersion);

    // Asked again, and after the lock has gone, it is word for word the same:
    // SAP takes any other text for another session.
    mac.clocks.unlock(before.ptpDomain);
    CHECK(SDPParser::generate(announced()) == SDPParser::generate(locked));
    CHECK(mac.manager.getTransmitStreams().front().second.ptpMasterMAC.empty());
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

TEST_CASE("A Clock Outlives Its Streams, And Not PTP Nor The Manager") {
    // Other devices may follow it, and a stream that comes back finds it locked.
    FakeClocks clocks;
    {
        auto in = makeRings(64);
        auto out = makeRings(64);
        StreamManager manager(in, out, clocks);
        manager.setAutoSave(false);
        manager.setCompatibilityProfile(CompatibilityProfileKind::RAVENNA);
        manager.setRequirePTPLock(true);
        manager.setPTPEnabled(true);
        const size_t channels = manager.getAvailableChannelCount();
        const StreamID waiting = manager.addStream(sessionIn(3));
        CHECK(manager.removeStream(waiting));
        CHECK(manager.getAvailableChannelCount() == channels);
        CHECK(clocks.running() == std::set<int>{3});

        clocks.lock(3);
        const StreamID again = manager.addStream(sessionIn(3));
        CHECK(manager.getStreamInfo(again)->state == StreamState::Idle);
        manager.removeAllStreams();
        CHECK(clocks.running() == std::set<int>{3});
        CHECK(clocks.starts() == 1);

        manager.setPTPEnabled(false);
        CHECK(clocks.running().empty());
        manager.setPTPEnabled(true);
        REQUIRE_FALSE(manager.addStream(sessionIn(4)).isNull());
        CHECK(clocks.running() == std::set<int>{4});
    }
    CHECK(clocks.running().empty());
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
    CHECK(mac.clocks.running() == std::set<int>{0, 5});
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
    CHECK_FALSE(isTaken(again.port));
    mac.clocks.lock(0);
    REQUIRE(mac.startsSoon(id));
    CHECK(isTaken(here.port));
}

TEST_CASE("A Sink Whose Source Changes Its Domain And Nothing Else Is On That Clock") {
    // By the announcement of its source, or by a controller.
    for (const bool announced : {true, false}) {
        CAPTURE(announced);
        Installation mac;
        SDPSession session = sessionIn(0);
        session.originAddress = "192.168.1.50";
        const StreamID id = mac.manager.addStream(session);
        const auto move = [&](int domain) {
            session.ptpDomain = domain;
            return announced ? mac.manager.updateReceiveStreamsFromAnnouncement(session) == 1
                             : mac.manager.repointReceiveStream(id, session);
        };

        // While it waits, and with its audio.
        CHECK(move(5));
        CHECK(mac.waits(id));
        CHECK(mac.manager.getStreamInfo(id)->ptp.domain == 5);
        CHECK(mac.clocks.running() == std::set<int>{0, 5});
        mac.clocks.lock(5);
        CHECK(mac.startsSoon(id));
        CHECK(move(6));
        CHECK(mac.waits(id));
        mac.clocks.lock(6);
        CHECK(mac.startsSoon(id));

        // One that has locked already is not waited for.
        CHECK(move(5));
        CHECK_FALSE(mac.waits(id));

        // And a profile that has one domain keeps the sink where it is.
        mac.manager.setCompatibilityProfile(CompatibilityProfileKind::AES67);
        CHECK_FALSE(move(9));
        CHECK(mac.manager.getStreamInfo(id)->ptp.domain == 5);
    }
}

TEST_CASE("A Sink That Cannot Start On Another Clock Goes On Waiting For The One It Had") {
    Installation mac;
    mac.manager.setIOActive(true);
    // Domain 5 runs and has locked, for a stream that is gone.
    REQUIRE(mac.manager.removeStream(mac.manager.addStream(sessionIn(5, "Before"))));
    mac.clocks.lock(5);

    const PortHolder other(0);   // some other program has its port
    REQUIRE(other.holds());
    SDPSession session = sessionIn(0);
    session.port = other.port();
    const StreamID id = mac.manager.addStream(session);
    REQUIRE(mac.waits(id));
    session.ptpDomain = 5;
    CHECK_FALSE(mac.manager.repointReceiveStream(id, session));
    CHECK(mac.waits(id));
    CHECK(mac.manager.getStreamInfo(id)->ptp.domain == 0);
    CHECK(mac.manager.getReceiveSessions().front().ptpDomain == 0);
}

TEST_CASE("A Start That Throws Is One That Failed, And Is Tried Again With The Audio") {
    Installation mac;
    mac.manager.setIOActive(true);
    std::atomic<int> failed{0};
    mac.manager.setStreamStatusCallback([&](const StreamInfo& info) {
        if (info.state == StreamState::Failed) ++failed;
    });
    const uint16_t port = freePort();
    const StreamID id = mac.manager.createTxStream("Sender", "239.69.4.2", 5004, 2,
                                                   createTestMapping(2, 0), port);
    REQUIRE(mac.waits(id));

    mac.clocks.breakThem(true);
    const int domain = mac.manager.getTransmitSessions().front().ptpDomain;
    mac.clocks.lock(domain);
    CHECK(waitFor([&] { return failed == 1; }, 5s));
    CHECK(mac.state(id) == StreamState::Failed);
    CHECK_FALSE(isTaken(port));   // the socket it had by then is closed

    mac.clocks.breakThem(false);
    mac.manager.setIOActive(false);
    mac.manager.setIOActive(true);
    CHECK(mac.state(id) == StreamState::Running);
    CHECK(isTaken(port));
    // The time comes from the clocks that the manager was given.
    CHECK(mac.clocks.askedForTime() == std::set<int>{domain});
}

TEST_CASE("A Stream That Cannot Start Again On Its New Channels Has Them, And Failed") {
    Installation mac;
    mac.manager.setIOActive(true);
    const uint16_t port = freePort();
    const StreamID id = mac.manager.createTxStream("Sender", "239.69.4.2", 5004, 2,
                                                   createTestMapping(2, 0), port);
    REQUIRE_FALSE(id.isNull());

    // One that waits goes on waiting.
    REQUIRE(mac.manager.updateMapping(id, createTestMapping(2, 6)));
    CHECK(mac.waits(id));
    CHECK_FALSE(isTaken(port));
    mac.clocks.lock(mac.manager.getTransmitSessions().front().ptpDomain);
    REQUIRE(waitFor([&] { return mac.state(id) == StreamState::Running; }, 5s));
    REQUIRE(mac.manager.updateMapping(id, createTestMapping(2, 8)));
    CHECK(mac.state(id) == StreamState::Running);
    CHECK(isTaken(port));

    mac.clocks.breakThem(true, std::this_thread::get_id());
    CHECK(mac.manager.updateMapping(id, createTestMapping(2, 4)));
    CHECK(mac.state(id) == StreamState::Failed);
    CHECK_FALSE(isTaken(port));
    CHECK(mac.manager.getMapping(id)->deviceChannelStart == 4);

    mac.clocks.breakThem(false);
    mac.manager.setIOActive(false);
    mac.manager.setIOActive(true);
    CHECK(mac.state(id) == StreamState::Running);
    CHECK(isTaken(port));

    // One that is refused changes nothing.
    ChannelMapping outside = createTestMapping(2, 0);
    outside.routes = {{0, 3}, {1, 128}};
    CHECK_FALSE(mac.manager.updateMapping(id, outside));
    CHECK(mac.state(id) == StreamState::Running);
    CHECK(mac.manager.getMapping(id)->deviceChannelStart == 4);
}

TEST_CASE("A Sender Sent Elsewhere Goes On, Or Goes On Waiting") {
    Installation mac;
    mac.manager.setIOActive(true);
    const uint16_t port = freePort();
    const StreamID id = mac.manager.createTxStream("Sender", "239.69.4.2", 5004, 2,
                                                   createTestMapping(2, 0), port);
    REQUIRE_FALSE(id.isNull());
    CHECK(mac.manager.repointTransmitStream(id, "239.69.4.3", 5004));
    CHECK(mac.waits(id));
    CHECK_FALSE(isTaken(port));

    const int domain = mac.manager.getTransmitSessions().front().ptpDomain;
    mac.clocks.lock(domain);
    REQUIRE(waitFor([&] { return mac.state(id) == StreamState::Running; }, 5s));
    mac.clocks.unlock(domain);
    CHECK(mac.manager.repointTransmitStream(id, "239.69.4.4", 5004));
    CHECK(mac.state(id) == StreamState::Running);
    CHECK(isTaken(port));
}

TEST_CASE("The Streams Can Be Asked For While The Clocks Stop") {
    // Stopping one joins its threads, which takes as long as it takes.
    struct Asking : StillClocks {
        std::atomic<bool> answered{false};
        bool inTime{false};
        std::thread asker;
        StreamManager* asked{nullptr};

        Asking() : StillClocks(true) {}
        void stop(int) override {
            asker = std::thread([this] {
                asked->getStreamCount();
                answered = true;
            });
            inTime = waitFor([this] { return answered.load(); }, 2s);
        }
    } clocks;
    auto in = makeRings(64);
    auto out = makeRings(64);
    StreamManager manager(in, out, clocks);
    clocks.asked = &manager;
    manager.setAutoSave(false);
    manager.setPTPEnabled(true);
    REQUIRE_FALSE(manager.addStream(sessionIn(0)).isNull());
    manager.setPTPEnabled(false);
    REQUIRE(clocks.asker.joinable());
    clocks.asker.join();
    CHECK(clocks.inTime);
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
    file.write(StreamConfigManager::toJSON(
        {StreamConfigManager::createConfig(sessionIn(4, "In"), createTestMapping(2, 0)), sender}));

    Installation mac;
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    CHECK(mac.manager.getUnloadedStreams().empty());
    CHECK(mac.clocks.running() == std::set<int>{0, 4});
    REQUIRE(mac.manager.getActiveStreams().size() == 2);
    for (const StreamInfo& info : mac.manager.getActiveStreams()) CHECK(mac.waits(info.id));

    // Each for its own clock.
    mac.clocks.lock(0);
    CHECK(mac.startsSoon(sending.streamID));
    for (const StreamInfo& info : mac.manager.getActiveStreams()) {
        CHECK(mac.waits(info.id) == (info.name == "In"));
    }

    // And one that waits is saved as any other.
    REQUIRE(mac.manager.saveAllStreams());
    CHECK(StreamConfigManager().loadConfig()->size() == 2);
}

TEST_CASE("The Manager Can Go While Its Streams Start") {
    // The clock is not locked for the stream that asks first, and is when it is
    // looked at again, which is at once: the manager goes at about that time.
    struct SecondTime : StillClocks {
        mutable std::atomic<bool> asked{false};

        SecondTime() : StillClocks(true) {}
        PTPDiagnostics diagnostics(int domain) const override {
            return asked.exchange(true) ? StillClocks::diagnostics(domain) : PTPDiagnostics{};
        }
    };
    auto in = makeRings(64);
    auto out = makeRings(64);
    std::atomic<int> told{0};
    for (int time = 0; time < 100; ++time) {
        SecondTime clocks;
        StreamManager manager(in, out, clocks);
        manager.setAutoSave(false);
        manager.setRequirePTPLock(true);
        manager.setPTPEnabled(true);
        manager.setStreamStatusCallback([&told](const StreamInfo&) { ++told; });
        REQUIRE_FALSE(manager.addStream(sessionIn(0)).isNull());
        std::this_thread::sleep_for(std::chrono::microseconds(10 * time));
    }
    CHECK(told <= 100);
}
