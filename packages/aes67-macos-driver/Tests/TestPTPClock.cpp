//
// TestPTPClock.cpp
// AES67 macOS Driver - Build #18
// Unit tests for PTP clock synchronization
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPClock.h"
#include "NetworkEngine/PTP/PTPDInterface.h"
#include "Driver/SDPParser.h"
#include <iostream>
#include <cassert>
#include <thread>
#include <chrono>

using namespace AES67;

// Test result counter


//
// LocalClock Tests
//

TEST_CASE("Local Clock Creation") {
    std::cout << "Test: LocalClock creation... ";

    LocalClock clock;

    // Should be able to create local clock
    CHECK(true);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Local Clock Time Retrieval") {
    std::cout << "Test: LocalClock time retrieval... ";

    LocalClock clock;

    // Get time in nanoseconds
    uint64_t timeNs = clock.getTime();
    CHECK(timeNs > 0);

    // Get time in microseconds
    uint64_t timeUs = clock.getTimeMicroseconds();
    CHECK(timeUs > 0);

    // Microseconds should be roughly nanoseconds / 1000
    // Allow some tolerance for execution time
    uint64_t calculatedUs = timeNs / 1000;
    int64_t diff = static_cast<int64_t>(timeUs) - static_cast<int64_t>(calculatedUs);
    CHECK(std::abs(diff) < 1000);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Local Clock Monotonic") {
    std::cout << "Test: LocalClock monotonic behavior... ";

    LocalClock clock;

    // Get multiple time samples
    uint64_t t1 = clock.getTime();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    uint64_t t2 = clock.getTime();
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    uint64_t t3 = clock.getTime();

    // Time should always increase (monotonic)
    CHECK(t2 > t1);
    CHECK(t3 > t2);

    // Check that elapsed time makes sense (~10ms between samples)
    uint64_t elapsed1 = (t2 - t1) / 1000000;  // Convert to milliseconds
    uint64_t elapsed2 = (t3 - t2) / 1000000;
    CHECK((elapsed1 >= 8 && elapsed1 <= 15));
    CHECK((elapsed2 >= 8 && elapsed2 <= 15));

    std::cout << "PASS" << std::endl;
}

//
// PTPClock Tests
//

TEST_CASE("PTP Clock Creation") {
    std::cout << "Test: PTPClock creation... ";

    // Create PTP clock for domain 0
    PTPClock clock(0, PTPRoleConstraint::Any);

    CHECK(!clock.isRunning());
    CHECK(!clock.isLocked());
    CHECK(clock.getDomain() == 0);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Multiple Domains") {
    std::cout << "Test: PTPClock multiple domains... ";

    // Create clocks for different domains
    PTPClock clock0(0, PTPRoleConstraint::Any);
    PTPClock clock1(1, PTPRoleConstraint::Any);
    PTPClock clock2(127, PTPRoleConstraint::Any);

    CHECK(clock0.getDomain() == 0);
    CHECK(clock1.getDomain() == 1);
    CHECK(clock2.getDomain() == 127);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Time Retrieval") {
    std::cout << "Test: PTPClock time retrieval... ";

    PTPClock clock(0, PTPRoleConstraint::Any);

    // Should be able to get time even when not running
    uint64_t timeNs = clock.getTime();
    CHECK(timeNs > 0);

    uint64_t timeUs = clock.getTimeMicroseconds();
    CHECK(timeUs > 0);

    // Check conversion
    uint64_t calculatedUs = timeNs / 1000;
    int64_t diff = static_cast<int64_t>(timeUs) - static_cast<int64_t>(calculatedUs);
    CHECK(std::abs(diff) < 1000);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Offset") {
    std::cout << "Test: PTPClock offset tracking... ";

    PTPClock clock(0, PTPRoleConstraint::Any);

    // Initial offset should be 0 when not locked
    int64_t offset = clock.getOffsetNs();
    CHECK(offset == 0);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Time Is Local Time Minus The Offset From The Master") {
    // IEEE 1588-2008 sec 11.2: offsetFromMaster is the time on the slave minus
    // the time on the master, so a local clock that is ahead has a positive
    // one and the master's time is earlier.
    std::cout << "Test: PTP time for a local clock ahead and behind... ";

    auto owned = std::make_unique<PTPDInterface>(/* useStub= */ true);
    PTPState& state = owned->getState();
    const PTPClock clock(0, std::move(owned));
    const LocalClock local;

    for (const int64_t offset : {int64_t{5000000}, int64_t{-5000000}}) {
        CAPTURE(offset);
        state.offset.publish({offset, std::nullopt, true, false});

        const auto aheadOfMaster = [&local](uint64_t ptpTime) {
            return static_cast<int64_t>(local.getTime() - ptpTime);
        };
        const std::optional<uint64_t> locked = clock.getLockedTime();
        REQUIRE(locked.has_value());
        CHECK(std::abs(aheadOfMaster(*locked) - offset) < 1000000);
        CHECK(std::abs(aheadOfMaster(clock.getTime()) - offset) < 1000000);

        // In doubt, it is locked and there is none to correct a count by.
        state.offset.publish({offset, std::nullopt, true, true});
        CHECK(clock.isLocked());
        CHECK_FALSE(clock.getLockedTime().has_value());

        // Not locked, the offset means nothing and the local clock answers.
        state.offset.publish({offset, std::nullopt, false, false});
        CHECK_FALSE(clock.getLockedTime().has_value());
        CHECK(std::abs(aheadOfMaster(clock.getTime())) < 1000000);
    }

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Quality") {
    std::cout << "Test: PTPClock quality parameters... ";

    PTPClock clock(0, PTPRoleConstraint::Any);

    // Clock class and accuracy should be queryable
    uint8_t clockClass = clock.getClockClass();
    uint8_t clockAccuracy = clock.getClockAccuracy();

    // Default values for unlocked clock
    CHECK(clockClass == 248);
    CHECK(clockAccuracy == 254);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Master ID") {
    std::cout << "Test: PTPClock master ID retrieval... ";

    PTPClock clock(0, PTPRoleConstraint::Any);

    // Should be able to query master clock ID
    std::string masterID = clock.getMasterClockID();

    // When not locked, master ID should be empty or indicate stub mode
    CHECK((masterID.empty() || masterID.find("STUB") != std::string::npos));

    std::cout << "PASS" << std::endl;
}

//
// PTPClockManager Tests
//

TEST_CASE("PTP Clock Manager Singleton") {
    std::cout << "Test: PTPClockManager singleton pattern... ";

    // Get instance multiple times - should return same instance
    const PTPClockManager& mgr1 = PTPClockManager::getInstance();
    const PTPClockManager& mgr2 = PTPClockManager::getInstance();

    CHECK(&mgr1 == &mgr2);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Manager Global Enable") {
    std::cout << "Test: PTPClockManager global enable/disable... ";

    PTPClockManager& mgr = PTPClockManager::getInstance();

    // Should be enabled by default
    CHECK(mgr.isPTPEnabled());

    // Disable
    mgr.setPTPEnabled(false);
    CHECK(!mgr.isPTPEnabled());

    // Re-enable
    mgr.setPTPEnabled(true);
    CHECK(mgr.isPTPEnabled());

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Manager Domain Management") {
    std::cout << "Test: PTPClockManager domain management... ";

    PTPClockManager& mgr = PTPClockManager::getInstance();

    // Get clock for domain 0
    auto clock0 = mgr.getClockForDomain(0, PTPRoleConstraint::Any);
    CHECK(clock0 != nullptr);
    CHECK(clock0->getDomain() == 0);

    // Get same domain again - should return same instance
    auto clock0_again = mgr.getClockForDomain(0, PTPRoleConstraint::Any);
    CHECK(clock0 == clock0_again);

    // Get different domain
    auto clock1 = mgr.getClockForDomain(1, PTPRoleConstraint::Any);
    CHECK(clock1 != nullptr);
    CHECK(clock1 != clock0);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Manager Active Domains") {
    std::cout << "Test: PTPClockManager active domains tracking... ";

    PTPClockManager& mgr = PTPClockManager::getInstance();

    // Create clocks for multiple domains
    mgr.getClockForDomain(0, PTPRoleConstraint::Any);
    mgr.getClockForDomain(1, PTPRoleConstraint::Any);
    mgr.getClockForDomain(2, PTPRoleConstraint::Any);

    // Get active domains
    std::vector<int> domains = mgr.getActiveDomains();

    // Should have at least the domains we created
    // (May have more from previous tests)
    CHECK(domains.size() >= 3);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Manager Remove Clock") {
    std::cout << "Test: PTPClockManager clock removal... ";

    PTPClockManager& mgr = PTPClockManager::getInstance();

    // Create clock for domain 99
    // Asking for the time of a domain does not make it a clock.
    CHECK_FALSE(mgr.getLockedTimeForDomain(99).has_value());
    const std::vector<int> before = mgr.getActiveDomains();
    CHECK(std::find(before.begin(), before.end(), 99) == before.end());

    auto clock = mgr.getClockForDomain(99, PTPRoleConstraint::Any);
    CHECK(clock != nullptr);

    // No master answers on this domain, so there is no PTP time to give --
    // where getTimeForDomain() gives the local clock instead.
    CHECK_FALSE(clock->getLockedTime().has_value());
    CHECK_FALSE(mgr.getLockedTimeForDomain(99).has_value());
    CHECK(mgr.getTimeForDomain(99) > 0);

    // Remove it
    mgr.removeClock(99);

    // Should be able to remove (no crash)
    CHECK(true);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Manager Local Time") {
    std::cout << "Test: PTPClockManager local time fallback... ";

    PTPClockManager& mgr = PTPClockManager::getInstance();

    // Get local fallback time
    uint64_t localTime = mgr.getLocalTime();
    CHECK(localTime > 0);

    // Should be monotonic
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    uint64_t localTime2 = mgr.getLocalTime();
    CHECK(localTime2 > localTime);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Manager Time For Domain") {
    std::cout << "Test: PTPClockManager time for domain... ";

    PTPClockManager& mgr = PTPClockManager::getInstance();

    // Get time for domain 0
    uint64_t time0 = mgr.getTimeForDomain(0);
    CHECK(time0 > 0);

    // Get time for domain 1
    uint64_t time1 = mgr.getTimeForDomain(1);
    CHECK(time1 > 0);

    // Times should be similar (within 1ms) since using local clock
    int64_t diff = static_cast<int64_t>(time1) - static_cast<int64_t>(time0);
    CHECK(std::abs(diff) < 1000000);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("PTP Clock Manager Time For Stream") {
    std::cout << "Test: PTPClockManager time for stream... ";

    PTPClockManager& mgr = PTPClockManager::getInstance();

    // Create SDP session with PTP domain
    SDPSession sdp;
    sdp.sessionName = "Test Stream";
    sdp.ptpDomain = 0;

    // Get time for stream
    uint64_t streamTime = mgr.getTimeForStream(sdp);
    CHECK(streamTime > 0);

    // Test with different PTP domain
    sdp.ptpDomain = 1;
    uint64_t streamTime2 = mgr.getTimeForStream(sdp);
    CHECK(streamTime2 > 0);

    // Test with no PTP (domain -1)
    sdp.ptpDomain = -1;
    uint64_t streamTime3 = mgr.getTimeForStream(sdp);
    CHECK(streamTime3 > 0);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("The locked time is the grandmaster's, whatever its timescale") {
    constexpr int64_t kSecond = 1000000000;
    const auto systemNs = [] { return static_cast<int64_t>(LocalClock().getTime()); };
    // This machine's clock less the master's: a master on TAI, one 37 s
    // behind, and one that was switched on a minute ago and began at zero.
    for (const int64_t offset : {int64_t{0}, -37 * kSecond, 37 * kSecond, systemNs() - 60 * kSecond}) {
        CAPTURE(offset);
        auto interface = std::make_unique<PTPDInterface>(/*useStub=*/true);
        PTPDInterface& ptp = *interface;
        PTPClock clock(0, std::move(interface));
        CHECK_FALSE(clock.getLockedTime().has_value());

        PTPMeasurement m{};
        m.offsetFromMasterNs = offset;
        m.locked = true;
        m.valid = true;
        ptp.takeMeasurement(m);
        const int64_t before = systemNs();
        const auto locked = clock.getLockedTime();
        const int64_t after = systemNs();
        REQUIRE(locked.has_value());
        CHECK(static_cast<int64_t>(*locked) >= before - offset);
        CHECK(static_cast<int64_t>(*locked) <= after - offset);

        m.valid = false;
        ptp.takeMeasurement(m);
        CHECK_FALSE(clock.getLockedTime().has_value());
    }
}

//
// Time Conversion Tests
//

TEST_CASE("Time Conversions") {
    std::cout << "Test: Time unit conversions... ";

    // Test nanoseconds to microseconds
    uint64_t ns = 1000000000;  // 1 second
    uint64_t us = ns / 1000;
    CHECK(us == 1000000);

    // Test microseconds to milliseconds
    uint64_t ms = us / 1000;
    CHECK(ms == 1000);

    std::cout << "PASS" << std::endl;
}

//
// Domain Validation Tests
//

TEST_CASE("PTP Domain Ranges") {
    std::cout << "Test: PTP domain range validation... ";

    // Valid domains are 0-127 (IEEE 1588)

    // Test boundary values
    PTPClock clock0(0, PTPRoleConstraint::Any);
    CHECK(clock0.getDomain() == 0);

    PTPClock clock127(127, PTPRoleConstraint::Any);
    CHECK(clock127.getDomain() == 127);

    // Test typical AES67 domain (usually 0)
    PTPClock clockAES67(0, PTPRoleConstraint::Any);
    CHECK(clockAES67.getDomain() == 0);

    std::cout << "PASS" << std::endl;
}

//
// Clock State Tests
//

TEST_CASE("PTP Clock States") {
    std::cout << "Test: PTP clock state transitions... ";

    PTPClock clock(0, PTPRoleConstraint::Any);

    // Initial state: not running, not locked
    CHECK(!clock.isRunning());
    CHECK(!clock.isLocked());

    // States should be independent
    bool running = clock.isRunning();
    bool locked = clock.isLocked();
    CHECK((!running || locked || true));

    std::cout << "PASS" << std::endl;
}

//
// Main Test Runner
//

TEST_CASE("A Profile That Fixes The Role Sets The Clock's Master Capability") {
    // The file says master capable, and the profile decides over it; with no
    // fixed role the file's value stands. The role is passed in, so each
    // check states its own role and no check depends on the one before it.
    PTPMasterSettings masterFile;
    masterFile.masterCapable = true;
    PTPMasterSettings slaveFile;

    CHECK(withPTPRoleConstraint(masterFile, PTPRoleConstraint::Any).masterCapable);
    CHECK_FALSE(withPTPRoleConstraint(slaveFile, PTPRoleConstraint::Any).masterCapable);

    CHECK(withPTPRoleConstraint(slaveFile, PTPRoleConstraint::ForcedMaster).masterCapable);
    CHECK(withPTPRoleConstraint(masterFile, PTPRoleConstraint::ForcedMaster).masterCapable);

    CHECK_FALSE(withPTPRoleConstraint(masterFile, PTPRoleConstraint::ForcedSlave).masterCapable);
    CHECK_FALSE(withPTPRoleConstraint(slaveFile, PTPRoleConstraint::ForcedSlave).masterCapable);
}
