//
// TestPTPDInterface.cpp
// AES67 macOS Driver
//
// Which of the two measures the network's clock, the PTP daemon or the slave of
// this process, and what is left of either when it stops. The daemon is its
// status socket, on a temporary path, and the network is the loopback, on ports
// that no other suite has.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPDInterface.h"
#include "NetworkEngine/PTP/PTPMaster.h"
#include "NetworkEngine/PTP/PTPService.h"
#include "NetworkEngine/PTP/PTPSlave.h"
#include "NetworkEngine/PTP/PTPTime.h"
#include "NetworkEngine/RTP/SenderTimestamp.h"
#include "support/PTPServiceFixture.h"
#include "support/PortHolder.h"
#include "support/WaitFor.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>

using namespace AES67;
using namespace AES67::TestSupport;

namespace {

/// Whether nobody on this host has the port open, by asking for it alone.
bool isFree(uint16_t port) { return PortHolder(port).holds(); }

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
/// Between two attempts to start, where that is what a case is about.
constexpr std::chrono::milliseconds kRetryPause{500};

PTPServiceStatus lockedStatus(int64_t offsetNs) {
    PTPServiceStatus status;
    status.locked = 1;
    status.clockClass = 6;
    status.offsetNs = offsetNs;
    status.grandmasterIdentity[7] = 0x2A;
    return status;
}

/// A grandmaster 37 s ahead of this host, as one on TAI is, on lo0.
class Grandmaster {
public:
    static constexpr int64_t kOffsetNs = -37'000'000'000;  // of this host from it

    explicit Grandmaster(uint16_t eventPort) : master_(configOf(eventPort), clock_) {
        REQUIRE(master_.start());
    }
    ~Grandmaster() { master_.stop(); }

private:
    class Tai : public InternalClockSource {
    public:
        uint64_t currentTimeNs() const override {
            return InternalClockSource::currentTimeNs() - kOffsetNs;
        }
    };
    static PTPMasterConfig configOf(uint16_t eventPort) {
        PTPMasterConfig config;
        config.interfaceName = "lo0";
        config.eventPort = eventPort;
        config.generalPort = eventPort + 1;
        config.logAnnounceInterval = -2;
        config.logSyncInterval = -3;
        config.logMinDelayReqInterval = -2;
        config.priority1 = 1;
        return config;
    }

    Tai clock_;
    PTPMaster master_;
};

/// A sender on the air: a packet a millisecond, by the clock of this host, and
/// its timestamp against what the interface says of the network's.
class Sender {
public:
    explicit Sender(PTPDInterface& ptp) : ptp_(ptp) {
        std::optional<uint64_t> begin;
        REQUIRE(waitFor([&] { return (begin = reference()).has_value(); }, kSoon));
        timestamp_.start(begin, 0);
    }

    /// Sends until it is done, or the time is over.
    template <typename Predicate>
    bool until(Predicate&& done, std::chrono::milliseconds budget) {
        return waitFor([&] {
            const auto due = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - since_).count();
            bool check = false;
            for (; sent_ < due; ++sent_) {
                timestamp_.advance();
                check = timestamp_.checkDue() || check;
            }
            if (check) {
                const auto now = reference();
                looked_ += now ? 1 : 0;
                moved_ += timestamp_.check(now) != RTP::SenderTimestamp::Change::None ? 1 : 0;
            }
            return done();
        }, budget);
    }

    /// As long as it takes to move the timestamp with a lock, and half as long
    /// again.
    template <typename Each>
    bool longEnough(Each&& each) {
        looked_ = 0;
        return until([&] { each(); return looked_ >= 30; }, std::chrono::milliseconds(15000));
    }

    int moved() const { return moved_; }

private:
    std::optional<uint64_t> reference() const {
        const auto offset = ptp_.getState().offset.lockedOffsetNs();
        if (!offset) return std::nullopt;
        return ptpSystemTimeNs() - static_cast<uint64_t>(*offset);
    }

    PTPDInterface& ptp_;
    RTP::SenderTimestamp timestamp_{48000, 48, 0};
    std::chrono::steady_clock::time_point since_{std::chrono::steady_clock::now()};
    int64_t sent_{0};
    int looked_{0};
    int moved_{0};
};

/// What is written to stderr while it lives. Put back also when a REQUIRE
/// leaves the case.
struct CaughtErrors {
    std::ostringstream log;
    std::streambuf* const before{std::cerr.rdbuf(log.rdbuf())};
    CaughtErrors() = default;
    CaughtErrors(const CaughtErrors&) = delete;
    CaughtErrors& operator=(const CaughtErrors&) = delete;
    ~CaughtErrors() { std::cerr.rdbuf(before); }
};

}  // namespace

TEST_CASE("A slave that cannot start leaves what a daemon with no lock says") {
    constexpr uint16_t kEvent = 10351;
    const std::string path = TempSocketPath("kept");
    PTPServiceServer server(path);
    REQUIRE(server.start());
    const PortHolder holder(kEvent);
    REQUIRE(holder.holds());
    PTPDInterface ptp(false);
    ptp.setServiceSocketPath(path);
    ptp.setLoopbackPorts(kEvent, kEvent + 1);
    ptp.setStartRetryPause(kRetryPause);
    REQUIRE(ptp.init("lo0"));
    ptp.start();

    PTPServiceStatus status;
    status.grandmasterIdentity[7] = 0x2A;
    const auto named = [&] {
        server.publish(status);
        return ptp.getDiagnostics().masterClockID == "00:00:00:00:00:00:00:2a";
    };
    REQUIRE(waitFor(named, std::chrono::milliseconds(4000)));
    // Past the grace a daemon without a lock is given, and several attempts.
    CHECK_FALSE(waitFor([&] { return !named(); }, std::chrono::milliseconds(7000)));
    ptp.stop();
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

TEST_CASE("The slave of this process measures until a daemon is locked, and again without one") {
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

    // Approved in System Settings, say. It is not taken before it has a lock,
    // and nothing of this process has the ports open after that.
    auto server = std::make_unique<PTPServiceServer>(path);
    REQUIRE(server->start());
    CHECK_FALSE(waitFor([&] { server->publish({}); return ptp.isUsingPrivilegedDaemon(); },
                        std::chrono::milliseconds(1500)));
    CHECK(waitFor([&] {
        server->publish(lockedStatus(-4242));
        return ptp.getState().offset.lockedOffsetNs() == -4242;
    }, kSoon));
    CHECK(ptp.isUsingPrivilegedDaemon());
    CHECK(isFree(kEvent));
    CHECK(isFree(kGeneral));
    CHECK(ptp.getDiagnostics().isConnected);

    server.reset();
    CHECK(waitFor([&] { return !ptp.isUsingPrivilegedDaemon(); }, kSoon));
    CHECK(waitFor(measures, std::chrono::milliseconds(1000)));
    CHECK_FALSE(ptp.getState().offset.locked());
    CHECK_FALSE(ptp.getDiagnostics().isConnected);

    ptp.stop();
    CHECK(isFree(kEvent));
}

TEST_CASE("A daemon that answers without a lock has some seconds to find one") {
    constexpr uint16_t kEvent = 10339;
    const std::string path = TempSocketPath("unlocked");
    PTPServiceServer server(path);
    REQUIRE(server.start());
    PTPDInterface ptp(false);
    ptp.setServiceSocketPath(path);
    ptp.setLoopbackPorts(kEvent, kEvent + 1);
    ptp.setStartRetryPause(kRetryPause);   // which is another time than that
    REQUIRE(ptp.init("lo0"));
    ptp.start();

    int changes = 0;
    bool daemon = false;
    const auto stays = [&](const PTPServiceStatus& status, std::chrono::milliseconds time) {
        (void)waitFor([&] {
            server.publish(status);
            const bool now = ptp.isUsingPrivilegedDaemon();
            changes += now != daemon ? 1 : 0;
            daemon = now;
            return false;
        }, time);
        return daemon;
    };
    // A lock that goes for less than that changes nothing.
    CHECK(stays(lockedStatus(-4242), std::chrono::milliseconds(1000)));
    CHECK(stays({}, std::chrono::milliseconds(3000)));
    CHECK(isFree(kEvent));
    CHECK(stays(lockedStatus(-4242), std::chrono::milliseconds(1000)));
    CHECK(stays({}, std::chrono::milliseconds(3000)));
    CHECK(changes == 1);
    // One that stays away does, once.
    CHECK_FALSE(stays({}, std::chrono::milliseconds(8000)));
    CHECK_FALSE(isFree(kEvent));
    CHECK(changes == 2);
    ptp.stop();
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

TEST_CASE("No change of who measures moves the timestamp of a sender that is on the air") {
    // One grandmaster, and two slaves of this host on the same ports: the
    // daemon's and this process's.
    constexpr uint16_t kEvent = 10335;
    const Grandmaster grandmaster(kEvent);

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
    Sender sender(ptp);

    // A daemon that has no lock, on an interface with no master, say: the slave
    // that has one keeps it.
    auto server = std::make_unique<PTPServiceServer>(path);
    REQUIRE(server->start());
    bool kept = true;
    CHECK(sender.longEnough([&] {
        server->publish({});
        kept = kept && !ptp.isUsingPrivilegedDaemon() && ptp.getState().offset.locked();
    }));
    CHECK(kept);

    // It starts to measure, and both ask the same master for the delay at once.
    // As two ports: they are one clock, and an answer names who asked.
    DelayRequests asked(kEvent);
    REQUIRE(daemon.start());
    const auto answered = ptp.getDiagnostics().delayRespMessagesReceived;
    const auto answeredToDaemon = [&] {
        PTPDiagnostics diagnostics;
        daemon.updateDiagnostics(diagnostics);
        return diagnostics.delayRespMessagesReceived;
    };
    CHECK(sender.until([&] { return daemon.isLocked() && answeredToDaemon() > 2 &&
                                    ptp.getDiagnostics().delayRespMessagesReceived > answered + 2; },
                       std::chrono::milliseconds(15000)));
    CHECK(sender.until([&] { return asked.ports().size() >= 2; }, std::chrono::milliseconds(3000)));
    CHECK(asked.ports() == std::set<int>{1, 2});

    // It says so, and takes the place of a slave that is locked too.
    const auto publish = [&] {
        const PTPLockedOffset::Reading reading = daemon.offset().read();
        PTPServiceStatus status = lockedStatus(reading.offsetNs);
        status.locked = reading.locked ? 1 : 0;
        status.offsetInDoubt = reading.inDoubt ? 1 : 0;
        server->publish(status);
    };
    const auto daemonMeasures = [&] {
        return ptp.isUsingPrivilegedDaemon() && ptp.getState().offset.locked();
    };
    const auto slaveMeasures = [&] {
        return !ptp.isUsingPrivilegedDaemon() && ptp.getState().offset.locked();
    };
    REQUIRE(slaveMeasures());
    CHECK(sender.until([&] { publish(); return daemonMeasures(); }, kSoon));
    CHECK(sender.longEnough(publish));

    // It answers and has lost its master: the slave is back.
    CHECK(sender.until([&] { server->publish({}); return slaveMeasures(); },
                       std::chrono::milliseconds(20000)));
    CHECK(sender.longEnough([&] { server->publish({}); }));

    // It has it again, and then it dies.
    CHECK(sender.until([&] { publish(); return daemonMeasures(); }, kSoon));
    CHECK(sender.longEnough(publish));
    server.reset();
    daemon.stop();
    CHECK(sender.until(slaveMeasures, std::chrono::milliseconds(20000)));
    CHECK(sender.longEnough([] {}));
    CHECK(sender.moved() == 0);
    ptp.stop();
}

TEST_CASE("A slave that cannot start is tried again, and that is said once") {
    constexpr uint16_t kEvent = 10341;
    const CaughtErrors caught;
    const std::ostringstream& log = caught.log;
    const std::string path = TempSocketPath("ports");
    auto server = std::make_unique<PTPServiceServer>(path);
    auto holder = std::make_unique<PortHolder>(kEvent);
    REQUIRE(holder->holds());
    REQUIRE(server->start());
    PTPDInterface ptp(false);
    ptp.setServiceSocketPath(path);
    ptp.setLoopbackPorts(kEvent, kEvent + 1);
    ptp.setStartRetryPause(kRetryPause);
    REQUIRE(ptp.init("lo0"));
    ptp.start();
    const PTPServiceStatus status = lockedStatus(Grandmaster::kOffsetNs);
    REQUIRE(waitFor([&] { server->publish(status); return ptp.getState().offset.locked(); }, kSoon));
    Sender sender(ptp);

    // The daemon goes while another program has the port.
    server.reset();
    CHECK(sender.until([&] {
        return ptp.getDiagnostics().masterClockID == "STUB-LOCAL-CLOCK (PTP START FAILED)";
    }, kSoon));
    CHECK_FALSE(ptp.getDiagnostics().isConnected);
    // Time for two more attempts.
    CHECK_FALSE(sender.until([&] { return ptp.getState().offset.locked(); },
                             kRetryPause * 5 / 2));
    CHECK_FALSE(ptp.isStubMode());

    holder.reset();
    {
        const Grandmaster grandmaster(kEvent);
        CHECK(sender.until([&] { return ptp.getState().offset.locked(); },
                           std::chrono::milliseconds(20000)));
        CHECK_FALSE(ptp.isUsingPrivilegedDaemon());
        CHECK(sender.longEnough([] {}));
        CHECK(sender.moved() == 0);
        ptp.stop();
    }
    CHECK(occurrences(log.str(), "Failed to bind event socket") == 1);
    CHECK(occurrences(log.str(), "Failed to start PTP slave") == 1);
}

TEST_CASE("A clock that can be master and cannot start is tried again, and that is said once") {
    constexpr uint16_t kEvent = 10345;
    const CaughtErrors caught;
    const std::ostringstream& log = caught.log;
    auto holder = std::make_unique<PortHolder>(kEvent);
    PTPDInterface ptp(false);
    ptp.enableMasterCapability(PTPClockSourceKind::Internal);
    ptp.setLoopbackPorts(kEvent, kEvent + 1);
    ptp.setStartRetryPause(kRetryPause);
    CHECK(holder->holds());
    CHECK(ptp.init("lo0"));
    ptp.start();
    CHECK_FALSE(ptp.isStubMode());
    // It says so all the time, also while it tries again. That takes a moment,
    // so it is asked without a pause.
    const auto failed = [&] {
        return ptp.getDiagnostics().masterClockID == "STUB-LOCAL-CLOCK (PTP START FAILED)";
    };
    bool saidSo = true;
    const auto end = std::chrono::steady_clock::now() + kRetryPause * 5 / 2;
    while (std::chrono::steady_clock::now() < end) saidSo = saidSo && failed();
    CHECK(saidSo);
    CHECK_FALSE(ptp.getDiagnostics().isLocked);

    // With the port free it starts, and is the master of a segment with none.
    holder.reset();
    CHECK(waitFor([&] { return !failed(); }, kRetryPause * 4));
    CHECK(waitFor([&] { return ptp.getDiagnostics().isLocked; }, std::chrono::milliseconds(20000)));
    CHECK(ptp.getRole() == PTPRole::Master);
    ptp.stop();
    CHECK_FALSE(ptp.getDiagnostics().isLocked);
    CHECK(isFree(kEvent));

    // One that is stopped while it tries does not go on trying.
    holder = std::make_unique<PortHolder>(kEvent);
    ptp.start();
    holder.reset();
    // It waits its pause before the first of them too.
    std::this_thread::sleep_for(kRetryPause / 5);
    CHECK(isFree(kEvent));
    ptp.stop();
    std::this_thread::sleep_for(kRetryPause * 5 / 2);
    CHECK(isFree(kEvent));
    CHECK_FALSE(ptp.getDiagnostics().isLocked);
    // Once at each outage.
    CHECK(occurrences(log.str(), "Failed to bind event socket") == 2);
    CHECK(occurrences(log.str(), "Failed to start PTP arbitrator") == 2);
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
    REQUIRE(ptp.getDiagnostics().isConnected);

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
    CHECK_FALSE(diag.isConnected);
    CHECK_FALSE(diag.isLocked);
    CHECK(diag.offsetNs == 0);
    CHECK_FALSE(diag.offsetStdDev.has_value());
    CHECK(diag.masterClockID.empty());
    CHECK(diag.clockClass == 255);
    CHECK(diag.clockAccuracy == 0xFE);
}

TEST_CASE("Before anything is measured there is no connection, and the domain is known") {
    // The Manager shows both: "Connected to PTP Master: Yes" with no PTP
    // connection at all is what it said once.
    bool stub = false;
    SUBCASE("stub mode") { stub = true; }
    SUBCASE("the network") {}
    PTPDInterface ptp(stub);
    ptp.setServiceSocketPath(TempSocketPath("nobody"));
    ptp.setLoopbackPorts(10343, 10344);
    ptp.setDomain(7);
    REQUIRE(ptp.init("lo0"));
    CHECK(ptp.getDiagnostics().currentDomain == 7);
    ptp.start();
    CHECK(ptp.isStubMode() == stub);
    CHECK_FALSE(ptp.getDiagnostics().isConnected);
    ptp.stop();
    CHECK(ptp.getDiagnostics().currentDomain == 7);
}
