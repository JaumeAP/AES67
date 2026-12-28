//
// TestPTPService.cpp
// AES67 macOS Driver
//
// The status socket between the PTP daemon and its readers. Both halves run
// in this process over a temporary path, so the protocol, the staleness rule
// and the version check are exercised without a daemon or a network.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPDInterface.h"
#include "NetworkEngine/PTP/PTPMaster.h"
#include "NetworkEngine/PTP/PTPService.h"
#include "NetworkEngine/PTP/PTPSlave.h"
#include "NetworkEngine/RTP/SenderTimestamp.h"
#include "support/RudeClient.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>

using namespace AES67;

namespace {

std::string TempSocketPath(const char* name) {
    return std::string("/tmp/aes67ptpd-test-") + name + "-"
           + std::to_string(::getpid()) + ".sock";
}

template <typename Predicate>
bool waitFor(Predicate&& done, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

} // namespace

TEST_CASE("A Published Status Reaches The Reader") {
    const std::string path = TempSocketPath("roundtrip");
    PTPServiceServer server(path);
    REQUIRE(server.start());

    PTPServiceClient client(path);
    REQUIRE(client.start());
    CHECK(waitFor([&] { return server.clientCount() == 1; },
                  std::chrono::milliseconds(2000)));

    PTPServiceStatus status;
    status.locked = 1;
    status.clockClass = 6;
    status.offsetNs = -12345;
    status.pathDelayNs = 54321;
    status.frequencyDriftPpb = 17.5;
    status.domain = 0;
    for (int i = 0; i < 8; ++i) status.grandmasterIdentity[i] = static_cast<uint8_t>(i + 1);

    // Published repeatedly: the reader may connect a moment after start().
    CHECK(waitFor([&] { server.publish(status); return client.isLocked(); },
                  std::chrono::milliseconds(3000)));

    CHECK(client.hasFreshStatus());
    CHECK(client.getOffsetNs() == -12345);
    CHECK(client.getPathDelayNs() == 54321);
    CHECK(client.getClockClass() == 6);
    CHECK(client.getFrequencyDriftPpb() == doctest::Approx(17.5));

    PTPServiceStatus copy;
    CHECK(client.lastStatus(&copy));
    for (int i = 0; i < 8; ++i) CHECK(copy.grandmasterIdentity[i] == i + 1);
    CHECK(copy.sequence > 0);
    CHECK(copy.length == sizeof(PTPServiceStatus));

    client.stop();
    server.stop();
}

TEST_CASE("Another version of the protocol comes with a later one of the driver") {
    // The driver that each version of the protocol came with. A version added
    // here is one that VERSION.txt has reached, and later than the last.
    struct Pair {
        uint32_t protocol;
        std::array<int, 4> driver;  // major, minor, patch, build
    };
    constexpr std::array<Pair, 2> kPairs{{{1, {0, 1, 3, 1}}, {2, {0, 1, 3, 2}}}};
    for (size_t i = 1; i < kPairs.size(); ++i) {
        CHECK(kPairs[i].protocol == kPairs[i - 1].protocol + 1);
        CHECK(kPairs[i].driver > kPairs[i - 1].driver);
    }
    CHECK(kPairs.back().protocol == kPTPServiceVersion);

    std::array<int, 4> now{};
    REQUIRE(std::sscanf(AES67_DRIVER_VERSION, "%d.%d.%d-build.%d",
                        &now[0], &now[1], &now[2], &now[3]) == 4);
    CHECK(now >= kPairs.back().driver);
}

TEST_CASE("A reader that has gone does not end the daemon") {
    const std::string path = TempSocketPath("gone");
    CHECK(TestSupport::inOwnProcess([&path] {
              PTPServiceServer server(path);
              PTPServiceClient client(path);
              if (!server.start() || !client.start()) return false;
              const auto connected = [&server](int count) {
                  return waitFor([&] { return server.clientCount() == count; },
                                 std::chrono::milliseconds(2000));
              };
              if (!connected(1)) return false;
              client.stop();
              server.publish(PTPServiceStatus{});
              return connected(0);
          }) == "");
}

TEST_CASE("Nothing Is Reported Before The Daemon Is There") {
    const std::string path = TempSocketPath("absent");
    PTPServiceClient client(path);
    REQUIRE(client.start());
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    // No daemon: not locked, no offset, and no pretending otherwise.
    CHECK(!client.hasFreshStatus());
    CHECK(!client.isLocked());
    CHECK(client.getOffsetNs() == 0);
    PTPServiceStatus copy;
    CHECK(!client.lastStatus(&copy));
    client.stop();
}

TEST_CASE("A Dead Daemon Stops Being Believed") {
    const std::string path = TempSocketPath("stale");
    auto server = std::make_unique<PTPServiceServer>(path);
    REQUIRE(server->start());

    PTPServiceClient client(path);
    REQUIRE(client.start());

    PTPServiceStatus status;
    status.locked = 1;
    status.offsetNs = 1000;
    CHECK(waitFor([&] { server->publish(status); return client.isLocked(); },
                  std::chrono::milliseconds(3000)));

    // The daemon dies. The last offset stays readable as history, but the
    // lock must not survive it: a stale measurement presented as a lock is
    // exactly how a driver ends up silently free-running.
    server.reset();
    CHECK(waitFor([&] { return !client.isLocked(); },
                  std::chrono::milliseconds(kPTPServiceStaleMs + 2000)));
    CHECK(!client.hasFreshStatus());
    CHECK(client.getOffsetNs() == 1000); // still there as history
    client.stop();
}

namespace {

/// The daemon of the version before, which goes on running when the driver is
/// updated: its status is 68 octets long and says version 1.
class OldDaemon {
public:
    explicit OldDaemon(std::string path) : path_(std::move(path)) {
        ::unlink(path_.c_str());
        listenFd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        REQUIRE(listenFd_ >= 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::snprintf(address.sun_path, sizeof(address.sun_path), "%s", path_.c_str());
        REQUIRE(::bind(listenFd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        REQUIRE(::listen(listenFd_, 4) == 0);
        thread_ = std::thread([this] { serve(); });
    }
    ~OldDaemon() {
        done_ = true;
        thread_.join();
        ::close(listenFd_);
        ::unlink(path_.c_str());
    }

private:
    void serve() {
        std::array<uint8_t, 68> status{};
        const std::array<uint32_t, 3> header{kPTPServiceMagic, 1, status.size()};
        std::memcpy(status.data(), header.data(), sizeof(header));
        status[16] = 1;  // locked
        while (!done_) {
            pollfd waiting{listenFd_, POLLIN, 0};
            if (::poll(&waiting, 1, 20) != 1) continue;
            const int reader = ::accept(listenFd_, nullptr, nullptr);
            if (reader < 0) continue;
            // Two in one go: a reader of a longer one waits for the second.
            std::array<uint8_t, 2 * 68> both{};
            std::copy(status.begin(), status.end(), both.begin());
            std::copy(status.begin(), status.end(), both.begin() + status.size());
            (void)::write(reader, both.data(), both.size());
            // Until it hangs up, which is what refusing it looks like.
            pollfd leaving{reader, POLLIN, 0};
            while (!done_ && ::poll(&leaving, 1, 20) == 0) {}
            ::close(reader);
        }
    }

    std::string path_;
    int listenFd_{-1};
    std::atomic<bool> done_{false};
    std::thread thread_;
};

int occurrences(const std::string& text, const std::string& what) {
    int found = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++found;
    return found;
}

} // namespace

TEST_CASE("A Daemon From Another Build Is Refused, And That Is Said Once") {
    const std::string path = TempSocketPath("version");
    std::ostringstream log;
    std::streambuf* const before = std::cerr.rdbuf(log.rdbuf());

    PTPServiceClient client(path);
    int refused = 0;
    const auto refusedAgain = [&](int times) {
        return waitFor([&] { return client.getRejectedCount() >= refused + times; },
                       std::chrono::milliseconds(3000));
    };
    bool each = true;
    bool accepted = false;
    {
        const OldDaemon old(path);
        each = each && client.start() && refusedAgain(5);
        CHECK(!client.isLocked());
        CHECK(client.getOffsetNs() == 0);
    }
    // It goes, one that is understood comes, and the old one is back: that is
    // another time to say it.
    {
        PTPServiceServer server(path);
        each = each && server.start();
        accepted = waitFor([&] { server.publish({}); return client.hasFreshStatus(); },
                           std::chrono::milliseconds(3000));
    }
    refused = client.getRejectedCount();
    {
        const OldDaemon old(path);
        each = each && refusedAgain(5);
    }
    client.stop();
    std::cerr.rdbuf(before);

    CHECK(each);
    CHECK(accepted);
    CHECK(occurrences(log.str(), "speaks version 1") == 2);
}

TEST_CASE("The Socket Is Cleaned Up And Reusable") {
    const std::string path = TempSocketPath("reuse");
    {
        PTPServiceServer first(path);
        REQUIRE(first.start());
        // A second server on the same path replaces the node rather than
        // failing: a daemon that crashed leaves one behind.
        PTPServiceServer second(path);
        CHECK(second.start());
        second.stop();
    }
    PTPServiceServer again(path);
    CHECK(again.start());
    again.stop();
}

TEST_CASE("PTPDInterface Reads The Daemon When Its Socket Is There") {
    // When the daemon's socket exists, the measurements come from there
    // rather than from a second PTP engine started inside this process.
    const std::string path = TempSocketPath("interface");
    auto server = std::make_unique<PTPServiceServer>(path);
    REQUIRE(server->start());

    PTPDInterface ptp(false);
    ptp.setServiceSocketPath(path);
    ptp.setLoopbackPorts(10337, 10338);
    REQUIRE(ptp.init("lo0"));
    CHECK(!ptp.isStubMode());
    ptp.start();

    PTPServiceStatus status;
    status.locked = 1;
    status.clockClass = 6;
    status.offsetNs = -4242;
    status.pathDelayNs = 8484;
    status.grandmasterIdentity[7] = 0x2A;
    CHECK(waitFor([&] {
        server->publish(status);
        return ptp.getState().offset.locked();
    }, std::chrono::milliseconds(4000)));
    CHECK(ptp.isUsingPrivilegedDaemon());
    CHECK(ptp.getState().offset.offsetNs() == -4242);
    CHECK(ptp.getDiagnostics().masterClockID == "00:00:00:00:00:00:00:2a");
    // The daemon has not said how steady it is, and that is not a zero.
    CHECK_FALSE(ptp.getDiagnostics().offsetStdDev.has_value());
    status.deviationKnown = 1;
    status.offsetDeviationNs = 777;
    CHECK(waitFor([&] {
        server->publish(status);
        return ptp.getDiagnostics().offsetStdDev.has_value();
    }, std::chrono::milliseconds(4000)));
    CHECK(ptp.getDiagnostics().offsetStdDev == 777.0);
    CHECK(ptp.getState().offset.read().deviationNs == 777);
    // Nor a lock that is lost, when it says that it is in doubt.
    CHECK(ptp.getState().offset.lockedOffsetNs() == -4242);
    status.offsetInDoubt = 1;
    CHECK(waitFor([&] {
        server->publish(status);
        return ptp.getState().offset.read().inDoubt;
    }, std::chrono::milliseconds(4000)));
    CHECK_FALSE(ptp.getState().offset.lockedOffsetNs().has_value());
    CHECK(ptp.getState().offset.locked());
    CHECK(ptp.getDiagnostics().isLocked);

    // Daemon gone: the lock has to go with it, and the offset with the lock:
    // nothing measures it any more.
    server.reset();
    CHECK(waitFor([&] { return !ptp.getState().offset.locked(); },
                  std::chrono::milliseconds(kPTPServiceStaleMs + 3000)));
    CHECK(waitFor([&] { return ptp.getState().offset.offsetNs() == 0; },
                  std::chrono::milliseconds(1000)));
    ptp.stop();
}

namespace {

/// Whether nobody on this host has the port open, by asking for it alone.
bool isFree(uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    REQUIRE(fd >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);
    const bool bound = ::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0;
    ::close(fd);
    return bound;
}

/// The port numbers that ask for the delay on a PTP event port of lo0: the
/// sourcePortIdentity of each Delay_Req (IEEE 1588-2008 sec 13.3).
class DelayRequests {
public:
    explicit DelayRequests(uint16_t port) : fd_(::socket(AF_INET, SOCK_DGRAM, 0)) {
        REQUIRE(fd_ >= 0);
        const int on = 1;
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        ::setsockopt(fd_, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port = htons(port);
        REQUIRE(::bind(fd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        ip_mreq group{};
        group.imr_multiaddr.s_addr = ::inet_addr("224.0.1.129");
        group.imr_interface.s_addr = htonl(INADDR_LOOPBACK);
        REQUIRE(::setsockopt(fd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &group, sizeof(group)) == 0);
    }
    ~DelayRequests() { ::close(fd_); }
    DelayRequests(const DelayRequests&) = delete;
    DelayRequests& operator=(const DelayRequests&) = delete;

    const std::set<int>& ports() {
        std::array<uint8_t, 256> message{};
        while (::recv(fd_, message.data(), message.size(), MSG_DONTWAIT) >= 44) {
            if ((message[0] & 0x0F) == 1) ports_.insert(message[28] << 8 | message[29]);
        }
        return ports_;
    }

private:
    int fd_;
    std::set<int> ports_;
};

constexpr std::chrono::milliseconds kSoon{kPTPServiceStaleMs + 3000};

PTPServiceStatus lockedStatus(int64_t offsetNs) {
    PTPServiceStatus status;
    status.locked = 1;
    status.clockClass = 6;
    status.offsetNs = offsetNs;
    status.grandmasterIdentity[7] = 0x2A;
    return status;
}

}  // namespace

TEST_CASE("The slave of this process measures until there is a daemon, and again without one") {
    constexpr uint16_t kEvent = 10331;
    constexpr uint16_t kGeneral = 10332;
    REQUIRE(isFree(kEvent));
    REQUIRE(isFree(kGeneral));
    const std::string path = TempSocketPath("later");
    PTPDInterface ptp(false);
    ptp.setServiceSocketPath(path);
    ptp.setLoopbackPorts(kEvent, kGeneral);
    REQUIRE(ptp.init("lo0"));
    ptp.start();
    const auto measures = [&] { return !isFree(kEvent) && !isFree(kGeneral); };
    CHECK(waitFor(measures, std::chrono::milliseconds(1000)));
    CHECK_FALSE(ptp.isUsingPrivilegedDaemon());

    // Approved in System Settings, say. Its first status is enough, locked or
    // not, and nothing of this process has the ports open after it.
    auto server = std::make_unique<PTPServiceServer>(path);
    REQUIRE(server->start());
    CHECK(waitFor([&] { server->publish({}); return ptp.isUsingPrivilegedDaemon(); }, kSoon));
    CHECK(isFree(kEvent));
    CHECK(isFree(kGeneral));
    CHECK_FALSE(ptp.getState().offset.locked());
    CHECK(waitFor([&] {
        server->publish(lockedStatus(-4242));
        return ptp.getState().offset.lockedOffsetNs() == -4242;
    }, kSoon));
    CHECK(ptp.getDiagnostics().isConnected);

    server.reset();
    CHECK(waitFor([&] { return !ptp.isUsingPrivilegedDaemon(); }, kSoon));
    CHECK(waitFor(measures, std::chrono::milliseconds(1000)));
    CHECK_FALSE(ptp.getState().offset.locked());

    ptp.stop();
    CHECK(isFree(kEvent));
}

TEST_CASE("A daemon that cannot be used leaves the work to the slave of this process") {
    constexpr uint16_t kEvent = 10333;
    const std::string path = TempSocketPath("useless");
    PTPDInterface ptp(false);
    ptp.setServiceSocketPath(path);
    ptp.setLoopbackPorts(kEvent, kEvent + 1);
    REQUIRE(ptp.init("lo0"));

    SUBCASE("of the version before") {
        const OldDaemon old(path);
        ptp.start();
        // Not before it has had the time to say something.
        std::this_thread::sleep_for(std::chrono::milliseconds(kPTPServiceStaleMs / 2));
        CHECK(isFree(kEvent));
        CHECK(waitFor([&] { return !isFree(kEvent); }, kSoon));
        CHECK_FALSE(ptp.isUsingPrivilegedDaemon());
        ptp.stop();
    }
    SUBCASE("on another domain") {
        PTPServiceServer server(path);
        REQUIRE(server.start());
        PTPServiceStatus status = lockedStatus(-4242);
        status.domain = 5;
        ptp.start();
        CHECK(waitFor([&] { server.publish(status); return !isFree(kEvent); }, kSoon));
        CHECK_FALSE(ptp.isUsingPrivilegedDaemon());
        CHECK_FALSE(ptp.getState().offset.locked());
        ptp.stop();
    }
}

TEST_CASE("A handover moves no timestamp of a sender that is on the air") {
    // One grandmaster, 37 s ahead as one on TAI is, and two slaves of this
    // host on the same ports: the daemon's and this process's.
    class Tai : public InternalClockSource {
    public:
        uint64_t currentTimeNs() const override {
            return InternalClockSource::currentTimeNs() + 37'000'000'000ULL;
        }
    } clock;
    constexpr uint16_t kEvent = 10335;
    PTPMasterConfig masterConfig;
    masterConfig.interfaceName = "lo0";
    masterConfig.eventPort = kEvent;
    masterConfig.generalPort = kEvent + 1;
    masterConfig.logAnnounceInterval = -2;
    masterConfig.logSyncInterval = -3;
    masterConfig.logMinDelayReqInterval = -2;
    masterConfig.priority1 = 1;
    PTPMaster master(masterConfig, clock);
    REQUIRE(master.start());

    PTPSlaveConfig daemonConfig;
    daemonConfig.interfaceName = "lo0";
    daemonConfig.eventPort = kEvent;
    daemonConfig.generalPort = kEvent + 1;
    daemonConfig.multicastLoopback = true;
    PTPSlave daemon(daemonConfig);

    const std::string path = TempSocketPath("handover");
    PTPDInterface ptp(false);
    ptp.setServiceSocketPath(path);
    ptp.setLoopbackPorts(kEvent, kEvent + 1);
    REQUIRE(ptp.init("lo0"));
    ptp.start();
    REQUIRE(waitFor([&] { return ptp.getState().offset.lockedOffsetNs().has_value(); },
                    std::chrono::milliseconds(15000)));

    // The sender: a packet a millisecond, by the clock of this host.
    const auto reference = [&]() -> std::optional<uint64_t> {
        const auto offset = ptp.getState().offset.lockedOffsetNs();
        if (!offset) return std::nullopt;
        return ptpSystemTimeNs() - static_cast<uint64_t>(*offset);
    };
    RTP::SenderTimestamp timestamp(48000, 48, 0);
    std::optional<uint64_t> begin;
    REQUIRE(waitFor([&] { return (begin = reference()).has_value(); }, kSoon));
    timestamp.start(begin, 0);
    const auto since = std::chrono::steady_clock::now();
    int64_t sent = 0;
    int moved = 0;
    int looked = 0;
    const auto send = [&](auto&& until, std::chrono::milliseconds budget) {
        return waitFor([&] {
            const auto due = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - since).count();
            bool check = false;
            for (; sent < due; ++sent) {
                timestamp.advance();
                check = timestamp.checkDue() || check;
            }
            if (check) {
                const auto now = reference();
                looked += now ? 1 : 0;
                moved += timestamp.check(now) != RTP::SenderTimestamp::Change::None ? 1 : 0;
            }
            return until();
        }, budget);
    };

    // The daemon comes, and both ask the same master for the delay at once. As
    // two ports: they are one clock, and an answer names who asked.
    DelayRequests asked(kEvent);
    REQUIRE(daemon.start());
    const auto answered = ptp.getDiagnostics().delayRespMessagesReceived;
    const auto answeredToDaemon = [&] {
        PTPDiagnostics diagnostics;
        daemon.updateDiagnostics(diagnostics);
        return diagnostics.delayRespMessagesReceived;
    };
    CHECK(send([&] { return daemon.isLocked() && answeredToDaemon() > 2 &&
                            ptp.getDiagnostics().delayRespMessagesReceived > answered + 2; },
               std::chrono::milliseconds(15000)));
    CHECK(send([&] { return asked.ports().size() >= 2; }, std::chrono::milliseconds(3000)));
    CHECK(asked.ports() == std::set<int>{1, 2});

    auto server = std::make_unique<PTPServiceServer>(path);
    REQUIRE(server->start());
    const auto publish = [&] {
        const PTPLockedOffset::Reading reading = daemon.offset().read();
        PTPServiceStatus status = lockedStatus(reading.offsetNs);
        status.locked = reading.locked ? 1 : 0;
        status.offsetInDoubt = reading.inDoubt ? 1 : 0;
        server->publish(status);
    };
    CHECK(send([&] { publish(); return ptp.isUsingPrivilegedDaemon() &&
                                       ptp.getState().offset.locked(); }, kSoon));
    // As long as it takes to move it, and half as long again.
    looked = 0;
    CHECK(send([&] { publish(); return looked >= 30; }, std::chrono::milliseconds(15000)));

    // And back.
    server.reset();
    daemon.stop();
    CHECK(send([&] { return !ptp.isUsingPrivilegedDaemon() && ptp.getState().offset.locked(); },
               std::chrono::milliseconds(20000)));
    looked = 0;
    CHECK(send([&] { return looked >= 30; }, std::chrono::milliseconds(15000)));
    CHECK(moved == 0);
    ptp.stop();
    master.stop();
}

TEST_CASE("Nothing of the last master is left once it is gone") {
    PTPDInterface ptp(true);  // no engine of its own: this case is the engine
    ptp.start();
    PTPMeasurement m{};
    m.offsetFromMasterNs = -4242;
    m.offsetDeviationNs = 12;
    m.frequencyDriftPpb = 17.5;
    m.clockClass = 6;
    m.clockAccuracy = 0x21;
    m.valid = true;
    // Measured and not locked yet: there to see and not to use.
    ptp.takeMeasurement(m);
    CHECK_FALSE(ptp.getState().offset.locked());
    CHECK_FALSE(ptp.getDiagnostics().isLocked);
    CHECK(ptp.getDiagnostics().offsetNs == -4242);
    m.locked = true;
    ptp.takeMeasurement(m);
    REQUIRE(ptp.getState().offset.lockedOffsetNs() == -4242);
    REQUIRE(ptp.getState().clockClass.load() == 6);
    REQUIRE(ptp.getDiagnostics().isLocked);

    SUBCASE("a measurement that is no longer valid") {
        m.valid = false;
        ptp.takeMeasurement(m);
    }
    SUBCASE("stopped") { ptp.stop(); }
    CHECK_FALSE(ptp.getState().offset.locked());
    CHECK(ptp.getState().offset.offsetNs() == 0);
    CHECK(ptp.getState().frequencyDrift.load() == doctest::Approx(0.0));
    CHECK(ptp.getState().clockClass.load() == 255);
    CHECK(ptp.getState().clockAccuracy.load() == 0xFE);
    const PTPDiagnostics diag = ptp.getDiagnostics();
    CHECK_FALSE(diag.isLocked);
    CHECK(diag.offsetNs == 0);
    CHECK_FALSE(diag.offsetStdDev.has_value());
    CHECK(diag.masterClockID.empty());
    CHECK(diag.clockClass == 255);
    CHECK(diag.clockAccuracy == 0xFE);
}

TEST_CASE("Falling back to stub mode reports no PTP connection") {
    // start() sets isConnected true unconditionally before it knows which
    // path it is taking, on the assumption every path below sets it back
    // down where that is wrong. Explicit stub mode is one such path, and a
    // slave whose sockets cannot be opened is another. Either way, the Manager
    // app's diagnostics read this field and reported "Connected to PTP Master:
    // Yes" with no PTP connection at all.
    PTPDInterface ptp(true);  // explicit stub mode: no network PTP whatsoever
    REQUIRE(ptp.init("lo0"));
    ptp.start();
    CHECK(ptp.isStubMode());
    CHECK(!ptp.getDiagnostics().isConnected);
    ptp.stop();
}

TEST_CASE("The daemon can be refused") {
    // It can be refused outright even when one is there.
    const std::string path = TempSocketPath("refused");
    PTPServiceServer server(path);
    REQUIRE(server.start());
    PTPDInterface direct(false);
    direct.setServiceSocketPath(path);
    direct.setPreferPrivilegedDaemon(false);
    direct.setLoopbackPorts(10339, 10340);
    REQUIRE(direct.init("lo0"));
    direct.start();
    CHECK_FALSE(isFree(10339));
    CHECK_FALSE(waitFor([&] { server.publish(lockedStatus(1)); return direct.isUsingPrivilegedDaemon(); },
                        std::chrono::milliseconds(600)));
    CHECK_FALSE(direct.getState().offset.locked());
    direct.stop();
    server.stop();
}
