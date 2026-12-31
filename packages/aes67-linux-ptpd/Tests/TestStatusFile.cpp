//
// TestStatusFile.cpp
// AES67 Linux PTP daemon
//
// What a program that watches the daemon reads, and when it is written.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "StatusFile.h"
#include "TruncationWatch.h"

#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>

using namespace AES67;
using namespace AES67::LinuxPtpd;

namespace {

const StatusFile::TimePoint kNow = StatusFile::TimePoint{} + std::chrono::milliseconds(123456789);

PTPClockIdentity identity(uint8_t last) {
    const uint8_t mac[6] = {0xB8, 0x27, 0xEB, 0x01, 0x02, last};
    return PTPClockIdentity::fromMAC(mac);
}

PortStatus someStatus() {
    PortStatus status;
    status.role = PortRole::Master;
    status.interfaceName = "eth0";
    status.presetName = "default";
    status.profileName = "aes67";
    status.priority1 = 128;
    status.clockClass = 13;
    status.clockName = "PHC /dev/ptp0";
    status.hardwareTimestamps = true;
    status.clockIdentity = identity(3);
    PTPAnnounceData ours{};
    ours.setGrandmasterId(identity(3));
    ours.dataset.priority1 = 128;
    ours.dataset.clockClass = 13;
    status.inCharge = ours;
    status.reference.available = true;
    status.reference.locked = true;
    status.reference.offsetNs = -12;
    status.reference.driftNsps = -18000.14;
    status.reference.edges = 4711;
    status.reference.rejected = 2;
    status.reference.haveEdge = true;
    status.reference.secondsSinceEdge = 0.4123;
    status.counters = {1, 2, 3, 4, 5, 6, 7};
    status.truncatedPackets = 8;
    return status;
}

std::string contents(const std::string& path) {
    std::ifstream file(path);
    return {std::istreambuf_iterator<char>(file), {}};
}

bool has(const std::string& text, const std::string& part) {
    return text.find(part) != std::string::npos;
}

}  // namespace

TEST_CASE("The file is what README.md says") {
    CHECK(statusJson(someStatus(), 99, kNow) ==
          "{\n"
          "  \"version\": 1,\n"
          "  \"pid\": " + std::to_string(::getpid()) + ",\n"
          "  \"counter\": 99,\n"
          "  \"monotonicMs\": 123456789,\n"
          "  \"role\": \"master\",\n"
          "  \"interface\": \"eth0\",\n"
          "  \"link\": true,\n"
          "  \"preset\": \"default\",\n"
          "  \"profile\": \"aes67\",\n"
          "  \"domain\": 0,\n"
          "  \"priority1\": 128,\n"
          "  \"clockClass\": 13,\n"
          "  \"clock\": \"PHC /dev/ptp0\",\n"
          "  \"timestamps\": \"hardware\",\n"
          "  \"syncsFailing\": false,\n"
          "  \"clockIdentity\": \"b8:27:eb:ff:fe:01:02:03\",\n"
          "  \"grandmaster\": {\"identity\": \"b8:27:eb:ff:fe:01:02:03\", \"self\": true, "
          "\"priority1\": 128, \"clockClass\": 13},\n"
          "  \"reference\": {\"state\": \"external\", \"locked\": true, \"offsetNs\": -12, "
          "\"driftNsps\": -18000.1, \"edges\": 4711, \"dropped\": 2, \"lastEdgeAgeMs\": 412},\n"
          "  \"messages\": {\"announce\": 1, \"sync\": 2, \"delayResp\": 4, "
          "\"syncWithoutFollowUp\": 3, \"malformed\": 5, \"requestsWithoutTimestamp\": 6, "
          "\"peerDelayRequests\": 7, \"truncatedPackets\": 8}\n"
          "}\n");
}

TEST_CASE("What there is not is null, and a better master is not ourselves") {
    PortStatus status = someStatus();
    status.role = PortRole::Passive;
    status.inCharge->setGrandmasterId(identity(9));
    CHECK(has(statusJson(status, 1, kNow), "\"b8:27:eb:ff:fe:01:02:09\", \"self\": false"));

    status.role = PortRole::NoLink;
    status.inCharge.reset();
    status.reference = {};
    const std::string text = statusJson(status, 1, kNow);
    CHECK(has(text, "\"role\": \"nolink\""));
    CHECK(has(text, "\"link\": false"));
    CHECK(has(text, "\"grandmaster\": null"));
    CHECK(has(text, "\"state\": \"internal\", \"locked\": false"));
    CHECK(has(text, "\"lastEdgeAgeMs\": null"));
}

TEST_CASE("It is written every second, and at once when the state changes") {
    const std::string path = "TestStatusFile.tmp.json";
    std::remove(path.c_str());
    StatusFile file(path);
    PortStatus status = someStatus();

    file.update(status, kNow);
    CHECK(has(contents(path), "\"counter\": 1,"));

    // A count or a measurement can wait for its second.
    ++status.counters.syncs;
    status.reference.offsetNs = 40;
    file.update(status, kNow + std::chrono::milliseconds(999));
    CHECK(has(contents(path), "\"counter\": 1,"));
    file.update(status, kNow + std::chrono::milliseconds(1000));
    CHECK(has(contents(path), "\"counter\": 2,"));
    CHECK(has(contents(path), "\"offsetNs\": 40"));

    status.reference.locked = false;
    status.clockClass = 248;
    file.update(status, kNow + std::chrono::milliseconds(1001));
    CHECK(has(contents(path), "\"counter\": 3,"));
    CHECK(has(contents(path), "\"clockClass\": 248"));

    status.syncsFailing = true;
    file.update(status, kNow + std::chrono::milliseconds(1002));
    CHECK(has(contents(path), "\"counter\": 4,"));
    CHECK(has(contents(path), "\"syncsFailing\": true"));

    status.role = PortRole::Stopped;
    REQUIRE(file.write(status, kNow + std::chrono::milliseconds(1003)));
    CHECK(has(contents(path), "\"role\": \"stopped\""));
    CHECK(has(contents(path), "\"link\": false"));
    // Nothing of the writing is left behind.
    CHECK_FALSE(std::ifstream(path + ".tmp").good());
    std::remove(path.c_str());
}

TEST_CASE("A place it cannot write to is said, and is no end") {
    StatusFile file("no-such-folder/status.json");
    CHECK_FALSE(file.write(someStatus(), kNow));
    CHECK_FALSE(file.write(someStatus(), kNow));
}

TEST_CASE("The kernel's count of packets cut short, from the start of the daemon") {
    const std::string path = "TestStatusFile-netstat.tmp";
    const auto write = [&](const char* values) {
        std::ofstream(path) << "TcpExt: SyncookiesSent InTruncatedPkts\nTcpExt: 0 77\n"
                            << "IpExt: InNoRoutes InTruncatedPkts InMcastPkts\n"
                            << values << "\n";
    };
    write("IpExt: 1 5 100");
    TruncationWatch watch(path);
    CHECK(watch.count() == 0);
    write("IpExt: 1 8 200");
    CHECK(watch.count() == 3);

    // Not there for a moment, or not a number: what was counted stays.
    std::remove(path.c_str());
    CHECK(watch.count() == 3);
    write("IpExt: 1 x 200");
    CHECK(watch.count() == 3);
    std::remove(path.c_str());

    TruncationWatch none("no-such-file");
    CHECK(none.count() == 0);
}

TEST_CASE("The packets cut short are counted once a second, and warned of once") {
    const std::string path = "TestStatusFile-poll.tmp";
    const auto write = [&](int count) {
        std::ofstream(path) << "IpExt: InTruncatedPkts\nIpExt: " << count << "\n";
    };
    write(5);
    TruncationWatch watch(path);
    CHECK_FALSE(watch.poll(kNow));
    write(7);
    CHECK_FALSE(watch.poll(kNow + std::chrono::milliseconds(999)));
    CHECK(watch.polled() == 0);
    CHECK(watch.poll(kNow + std::chrono::milliseconds(1000)));
    CHECK(watch.polled() == 2);
    write(9);
    CHECK_FALSE(watch.poll(kNow + std::chrono::milliseconds(2000)));
    CHECK(watch.polled() == 4);
    std::remove(path.c_str());
}
