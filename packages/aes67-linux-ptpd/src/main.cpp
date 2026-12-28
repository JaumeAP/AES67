//
// main.cpp
// AES67 Linux PTP daemon
// A PTP grandmaster for a Raspberry Pi 5, or any Linux machine whose NIC
// keeps a PTP hardware clock.
//
// Usage:
//   aes67-ptpd [--interface eth0] [--profile aes67] [--priority1 128]
//              [--priority2 128] [--utc-offset 37] [--phc /dev/ptp0]
//              [--reference] [--reference-channel 0] [--reference-pin 0]
//              [--allow-software-timestamps] [--verbose]
//
// It needs CAP_NET_ADMIN to turn the NIC's timestamping on and CAP_NET_BIND_SERVICE
// for ports 319 and 320. The systemd unit in systemd/ grants exactly those two
// and nothing else.
//
#include "ExternalReference.h"
#include "Grandmaster.h"
#include "Options.h"
#include "PhcClock.h"
#include "PtpSockets.h"
#include "ReferenceLoop.h"

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>

namespace {

std::atomic<bool> g_running{true};

/// Inside this the clock counts as being on the pulse.
constexpr int64_t kLockWindowNs = 100;

void handleSignal(int) { g_running.store(false, std::memory_order_release); }

}  // namespace

int main(int argc, char** argv) {
    using namespace AES67::LinuxPtpd;

    CommandLine cli;
    switch (parseCommandLine(argc, argv, cli)) {
        case CommandLineResult::UsagePrinted: return 0;
        case CommandLineResult::Bad: return 2;
        case CommandLineResult::Ok: break;
    }

    const GrandmasterConfig& config = cli.config;
    const std::string& phcDevice = cli.phcDevice;
    const bool allowSoftwareTimestamps = cli.allowSoftwareTimestamps;
    const bool useReference = cli.useReference;
    const unsigned int referenceChannel = cli.referenceChannel;

    // The status line is one a second and has to arrive as it is written: on
    // a pipe -- which is what systemd hands a service -- stdout is block
    // buffered by default, and a daemon that says nothing for a minute and
    // then says sixty things is not reporting, it is confessing.
    ::setvbuf(stdout, nullptr, _IOLBF, 0);

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    // A slave that goes away mid-send must not take the daemon with it.
    std::signal(SIGPIPE, SIG_IGN);

    PhcClock clock;
    std::string error;
    if (!clock.open(config.interfaceName, phcDevice, error)) {
        std::fprintf(stderr, "[ptpd] %s\n", error.c_str());
        if (!allowSoftwareTimestamps) {
            std::fprintf(stderr,
                         "[ptpd] refusing to announce a time this machine cannot "
                         "stamp; pass --allow-software-timestamps to run anyway\n");
            return 1;
        }
        std::fprintf(stderr, "[ptpd] carrying on with the system clock\n");
    }

    PtpSockets sockets;
    if (!sockets.open(config.interfaceName, allowSoftwareTimestamps, error)) {
        std::fprintf(stderr, "[ptpd] %s\n", error.c_str());
        return 1;
    }
    // Packets the kernel stamps are stamped with the system clock, and what is
    // announced has to be the same one.
    if (!sockets.hardwareTimestamps()) clock.close();

    // The reference is what turns a precise clock into a right one. Without
    // it every device on the network agrees with this one and the whole
    // network drifts together, away from the studio.
    ExternalReference pulse;
    std::optional<ReferenceLoop> reference;
    if (useReference) {
        if (!pulse.enable(clock, referenceChannel, cli.referencePin, error)) {
            std::fprintf(stderr, "[ptpd] %s\n", error.c_str());
            std::fprintf(stderr,
                         "[ptpd] refusing to run disciplined when the reference "
                         "cannot be stamped by the clock that stamps the packets\n");
            return 1;
        }
        reference.emplace(pulse, kLockWindowNs, pulse.currentFrequency());
        reference->restart(std::chrono::steady_clock::now(), pulse.mayBeArmed());
        std::printf("[ptpd] reference on channel %u of %s, free-running until it locks\n",
                    referenceChannel, clock.devicePath().c_str());
    }

    Grandmaster grandmaster(sockets, clock, config, reference ? &*reference : nullptr);
    if (!grandmaster.start(std::chrono::steady_clock::now(), error) ||
        !grandmaster.run(g_running, error)) {
        std::fprintf(stderr, "[ptpd] %s\n", error.c_str());
        return 1;
    }
    std::printf("[ptpd] stopped\n");
    return 0;
}
