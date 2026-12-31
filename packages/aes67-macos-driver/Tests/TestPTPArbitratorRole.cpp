//
// TestPTPArbitratorRole.cpp
// AES67 macOS Driver
//
// What the arbitrator says once it is the grandmaster, which takes a silence as
// long as the Announce timeout: a suite apart from TestPTPArbitrator, so that
// the gate, which leaves out what waits by the clock, runs that one.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPArbitrator.h"
#include "NetworkEngine/PTP/PTPClockSource.h"
#include "NetworkEngine/PTP/PTPDiagnostics.h"

#include <chrono>
#include <thread>

using namespace AES67;

TEST_CASE("The Grandmaster Has No Deviation, Which Is Not One Of Zero") {
    PTPArbitratorConfig config;
    config.interfaceName = "lo0";
    config.clockSourceKind = PTPClockSourceKind::Internal;
    config.masterConfig.eventPort = 20329;  // not TestPTPArbitrator's
    config.masterConfig.generalPort = 20330;
    config.masterConfig.logAnnounceInterval = -2;  // master after 750 ms of silence
    config.slaveConfig.eventPort = 20329;
    config.slaveConfig.generalPort = 20330;

    PTPArbitrator arbitrator(config);
    REQUIRE(arbitrator.start());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (arbitrator.role() != PTPRole::Master && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    REQUIRE(arbitrator.role() == PTPRole::Master);

    // What the slave measured before it took over is not of this role either.
    PTPDiagnostics diag;
    diag.offsetNs = 1234;
    diag.offsetStdDev = 50.0;
    arbitrator.updateDiagnostics(diag);
    CHECK(diag.role == PTPDiagnostics::Role::Master);
    CHECK(diag.isLocked);
    CHECK(diag.offsetNs == 0);
    CHECK_FALSE(diag.offsetStdDev.has_value());

    arbitrator.stop();
}
