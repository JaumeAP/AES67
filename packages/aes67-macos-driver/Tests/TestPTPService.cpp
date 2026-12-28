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
#include "NetworkEngine/PTP/PTPService.h"
#include "support/RudeClient.h"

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
    REQUIRE(ptp.init("lo0"));
    CHECK(ptp.isUsingPrivilegedDaemon());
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
    // down where that is wrong. Explicit stub mode is one such path; without
    // root, binding 319/320 fails and PTPDInterface falls back to it too --
    // this repository's own PTPSlave has never been run against a real
    // grandmaster for exactly that reason. Either way, the Manager app's
    // diagnostics read this field and reported "Connected to PTP Master:
    // Yes" with no PTP connection at all.
    PTPDInterface ptp(true);  // explicit stub mode: no network PTP whatsoever
    REQUIRE(ptp.init("lo0"));
    ptp.start();
    CHECK(ptp.isStubMode());
    CHECK(!ptp.getDiagnostics().isConnected);
    ptp.stop();
}

TEST_CASE("Without The Daemon The In-Process Path Is Unchanged") {
    // No socket at that path: init() must take the old road, not wait for a
    // daemon that is not coming.
    PTPDInterface ptp(false);
    ptp.setServiceSocketPath(TempSocketPath("missing"));
    REQUIRE(ptp.init("lo0"));
    CHECK(!ptp.isUsingPrivilegedDaemon());

    // And it can be refused outright even when one is there.
    const std::string path = TempSocketPath("refused");
    PTPServiceServer server(path);
    REQUIRE(server.start());
    PTPDInterface direct(false);
    direct.setServiceSocketPath(path);
    direct.setPreferPrivilegedDaemon(false);
    REQUIRE(direct.init("lo0"));
    CHECK(!direct.isUsingPrivilegedDaemon());
    server.stop();
}
