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

#include "NetworkEngine/PTP/PTPService.h"
#include "support/PTPServiceFixture.h"
#include "support/RudeClient.h"
#include "support/WaitFor.h"

#include <chrono>
#include <cstdint>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>

using namespace AES67;
using namespace AES67::TestSupport;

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
