//
// TestClocks.cpp
// AES67 Linux audio
//
// The two clocks: the system's with a kernel that says what the test wants,
// and PTP against the shared PTPMaster over the loopback, on ports that need
// no privilege.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPClockSource.h"
#include "NetworkEngine/PTP/PTPMaster.h"
#include "PtpStreamClock.h"
#include "SystemStreamClock.h"
#include "support/FakeParts.h"

#include <cstdlib>

using namespace AES67;
using namespace AES67::LinuxAudio;
using namespace AES67::LinuxAudio::Test;

namespace {

#ifdef __APPLE__
constexpr const char* kLoopback = "lo0";
#else
constexpr const char* kLoopback = "lo";
#endif

constexpr int64_t kSecond = 1'000'000'000;

/// How far the reference is from the system's clock, in seconds.
double secondsAhead(const StreamClock::Reference& reference) {
    const auto now = reference();
    REQUIRE(now);
    return static_cast<double>(static_cast<int64_t>(*now) - systemNanoseconds()) / kSecond;
}

}  // namespace

TEST_CASE("The system clock locks when something disciplines it, and keeps on after") {
    KernelClock kernel;
    ClockSettings settings;
    settings.ptp = false;
    settings.grandmaster = "00-1D-C1-FF-FE-12-34-56";
    SystemStreamClock clock(settings, [&] { return kernel; });
    const auto reference = clock.reference();

    clock.tick();
    CHECK(clock.status().state == ClockState::Unlocked);
    CHECK(clock.status().note.find("STA_UNSYNC") != std::string::npos);
    CHECK_FALSE(reference());

    kernel.synchronised = true;
    clock.tick();
    CHECK(clock.status().state == ClockState::Locked);
    CHECK(clock.status().grandmaster == settings.grandmaster);
    // TAI is 37 s ahead of UTC since 2017-01-01 (IERS Bulletin C 52).
    CHECK(secondsAhead(reference) == doctest::Approx(37.0).epsilon(0.001));

    kernel.synchronised = false;
    clock.tick();
    CHECK(clock.status().state == ClockState::Holdover);
    CHECK_FALSE(reference());
}

TEST_CASE("What the kernel knows of TAI goes before the configuration") {
    ClockSettings settings;
    settings.taiOffset = 40;
    KernelClock kernel{true, 0};
    SystemStreamClock clock(settings, [&] { return kernel; });
    clock.tick();
    CHECK(secondsAhead(clock.reference()) == doctest::Approx(40.0).epsilon(0.001));
    CHECK(clock.status().note.find("40 s") != std::string::npos);
    kernel.taiOffset = 38;
    clock.tick();
    CHECK(secondsAhead(clock.reference()) == doctest::Approx(38.0).epsilon(0.001));
    CHECK(clock.status().note.find("kernel") != std::string::npos);
}

TEST_CASE("An identity is written the way SDP has it") {
    CHECK(asRefclkIdentity("00:1d:c1:ff:fe:12:34:56") == "00-1D-C1-FF-FE-12-34-56");
    CHECK(asRefclkIdentity("").empty());
}

TEST_CASE("PTP: locks to a grandmaster, names it, and holds over when it goes") {
    PTPSlaveConfig slave;
    slave.interfaceName = kLoopback;
    slave.eventPort = 10419;
    slave.generalPort = 10420;
    slave.announceIntervalMs = 250;
    slave.delayReqIntervalMs = 250;
    slave.multicastLoopback = true;
    PtpStreamClock clock(slave);
    const auto reference = clock.reference();
    const auto tick = [&] { clock.tick(); };
    clock.tick();
    CHECK(clock.status().state == ClockState::Unlocked);
    CHECK(clock.status().grandmaster.empty());
    CHECK_FALSE(reference());

    PTPMasterConfig config;
    config.interfaceName = kLoopback;
    config.eventPort = 10419;
    config.generalPort = 10420;
    config.logAnnounceInterval = -2;
    config.logSyncInterval = -3;
    // A grandmaster on TAI. No clock of this host is moved for it, and what is
    // sent is stamped in TAI.
    class Tai : public InternalClockSource {
        uint64_t currentTimeNs() const override {
            return InternalClockSource::currentTimeNs() + 37 * kSecond;
        }
    } source;
    PTPMaster master(config, source);
    REQUIRE(master.start());

    REQUIRE(within(20.0, tick, [&] { return clock.status().state == ClockState::Locked; }));
    const std::string grandmaster = clock.status().grandmaster;
    CHECK(grandmaster.size() == 23);  // eight pairs and seven dashes
    CHECK(grandmaster[2] == '-');
    CHECK(std::abs(secondsAhead(reference) - 37.0) < 0.010);
    REQUIRE(clock.status().offsetNs);
    CHECK(std::llabs(*clock.status().offsetNs + 37 * kSecond) < kSecond / 100);
    CHECK(clock.status().deviationNs.value_or(-1) >= 0);
    CHECK(clock.status().note.empty());

    master.stop();
    REQUIRE(within(20.0, tick, [&] { return clock.status().state == ClockState::Holdover; }));
    CHECK(clock.status().grandmaster == grandmaster);
    CHECK_FALSE(reference());
}
