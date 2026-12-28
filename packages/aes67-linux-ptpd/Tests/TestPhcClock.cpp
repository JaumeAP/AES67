//
// TestPhcClock.cpp
// aes67-linux-ptpd - Tests
//
// The ioctls, against a PTP hardware clock of the kernel. Linux only, as root,
// and only where there is one: AES67_TEST_PHC names an interface that has it,
// AES67_TEST_OTHER_PHC the device of another. The kernel's netdevsim makes
// both on any machine, and scripts/network-tests.py does so. Its clocks have
// no external timestamps, which is how a Raspberry Pi 5 is. Without the two
// names it ends with 77, which CTest counts as skipped and not as passed.
//
#define DOCTEST_CONFIG_IMPLEMENT
#include "doctest.h"

#include "ExternalReference.h"
#include "PhcClock.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

using namespace AES67::LinuxPtpd;

namespace {

std::string fromEnvironment(const char* name) {
    const char* value = std::getenv(name);
    return value != nullptr ? value : "";
}

/// The clock's reading minus the steady clock's.
double secondsAhead(const PhcClock& clock) {
    return static_cast<double>(clock.currentTimeNs()) * 1e-9 -
           std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
               .count();
}

}  // namespace

TEST_CASE("The clock that is opened is the one that stamps the packets") {
    const std::string interfaceName = fromEnvironment("AES67_TEST_PHC");
    std::string error;
    PhcClock found;
    REQUIRE(found.open(interfaceName, "", error));
    CHECK(found.isHardware());

    PhcClock named;
    CHECK(named.open(interfaceName, found.devicePath(), error));

    PhcClock other;
    error.clear();
    CHECK_FALSE(other.open(interfaceName, fromEnvironment("AES67_TEST_OTHER_PHC"), error));
    CHECK_FALSE(other.isHardware());
    CHECK(error.find("stamped by " + found.devicePath()) != std::string::npos);

    PhcClock notAClock;
    CHECK_FALSE(notAClock.open(interfaceName, "/dev/null", error));
    PhcClock none;
    CHECK_FALSE(none.open("lo", "", error));
}

TEST_CASE("A clock without external timestamps is refused as a reference") {
    const std::string interfaceName = fromEnvironment("AES67_TEST_PHC");
    std::string error;
    PhcClock clock;
    REQUIRE(clock.open(interfaceName, "", error));
    ExternalReference pulse;
    CHECK_FALSE(pulse.enable(clock, 0, 0, error));
    CHECK(error.find("no external timestamp channel") != std::string::npos);
    // It is still a clock that can be moved, and it moves the way it is told.
    // Forward first: it starts at zero, and cannot go below it.
    REQUIRE(pulse.stepClock(10000000000));
    const double before = secondsAhead(clock);
    REQUIRE(pulse.stepClock(-1500000000));
    CHECK(secondsAhead(clock) - before == doctest::Approx(-1.5).epsilon(0.02));
    REQUIRE(pulse.stepClock(2500000000));
    CHECK(secondsAhead(clock) - before == doctest::Approx(1.0).epsilon(0.02));

    REQUIRE(pulse.setFrequency(-12345));
    CHECK(pulse.currentFrequency() == doctest::Approx(-12345).epsilon(0.001));
    // 100 ppm for two seconds is 200 us.
    REQUIRE(pulse.setFrequency(100000));
    const double start = secondsAhead(clock);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    CHECK(secondsAhead(clock) - start == doctest::Approx(200e-6).epsilon(0.1));
    REQUIRE(pulse.setFrequency(0));
}

int main(int argc, char** argv) {
    for (const char* name : {"AES67_TEST_PHC", "AES67_TEST_OTHER_PHC"}) {
        if (!fromEnvironment(name).empty()) continue;
        std::printf("%s is not set: nothing checked\n", name);
        return 77;
    }
    return doctest::Context(argc, argv).run();
}
