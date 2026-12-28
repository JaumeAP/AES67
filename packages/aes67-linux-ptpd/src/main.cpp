//
// main.cpp
// AES67 Linux PTP daemon
// A PTP grandmaster for a Raspberry Pi Compute Module 5, or any Linux machine
// whose NIC keeps a PTP hardware clock.
//
// The options are in README.md, and in Options.cpp, which reads them.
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
#include "StatusFile.h"
#include "TruncationWatch.h"

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <string>
#include <thread>
#include <utility>

namespace {

std::atomic<bool> g_running{true};
std::atomic<bool> g_readPresetAgain{false};

void handleSignal(int) { g_running.store(false, std::memory_order_release); }
void handleHangup(int) { g_readPresetAgain.store(true, std::memory_order_release); }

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
    std::signal(SIGHUP, handleHangup);
    // A slave that goes away mid-send must not take the daemon with it.
    std::signal(SIGPIPE, SIG_IGN);

    // A file that is of no use is no reason to leave a studio without a clock:
    // the preset of the command line is in place already.
    std::string error;
    if (!choosePreset(cli, error)) {
        std::fprintf(stderr, "[ptpd] %s: running with preset %s\n", error.c_str(),
                     config.preset.name);
    }

    // Whatever is wrong with the interface or the ports is wrong with either
    // kind of timestamps, and is said as it is.
    PtpSockets sockets;
    if (!sockets.open(config.interfaceName, error)) {
        std::fprintf(stderr, "[ptpd] %s\n", error.c_str());
        return 1;
    }

    // One clock is announced and stamps the packets: the NIC's, or the system's
    // with the kernel's timestamps. Both of the NIC's halves, or neither.
    PhcClock clock;
    if (!clock.open(config.interfaceName, phcDevice, error) ||
        !sockets.useHardwareTimestamps(error)) {
        if (!allowSoftwareTimestamps) {
            std::fprintf(stderr, "[ptpd] %s (--allow-software-timestamps runs without a "
                                 "hardware clock)\n", error.c_str());
            return 1;
        }
        std::fprintf(stderr, "[ptpd] %s: carrying on with the system clock\n", error.c_str());
        clock.close();
    }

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
        reference.emplace(pulse, config.preset.lockWindowNs, pulse.currentFrequency());
        reference->restart(std::chrono::steady_clock::now(), pulse.mayBeArmed());
        std::printf("[ptpd] reference on channel %u of %s, free-running until it locks\n",
                    referenceChannel, clock.devicePath().c_str());
    }

    Grandmaster grandmaster(sockets, clock, config, reference ? &*reference : nullptr);
    grandmaster.start(std::chrono::steady_clock::now());
    std::optional<StatusFile> statusFile;
    if (!cli.statusFile.empty()) statusFile.emplace(cli.statusFile);
    TruncationWatch truncation;
    uint64_t truncated = 0;
    auto nextTruncationCheck = std::chrono::steady_clock::now();

    while (g_running.load(std::memory_order_acquire)) {
        const auto now = std::chrono::steady_clock::now();
        if (g_readPresetAgain.exchange(false, std::memory_order_acq_rel)) {
            if (choosePreset(cli, error)) {
                grandmaster.reconfigure(cli.config.preset, now);
            } else {
                std::fprintf(stderr, "[ptpd] %s: nothing changed\n", error.c_str());
            }
        }
        if (!grandmaster.tick(now, error)) {
            std::fprintf(stderr, "[ptpd] %s\n", error.c_str());
            return 1;
        }
        if (now >= nextTruncationCheck) {
            nextTruncationCheck = now + std::chrono::seconds(1);
            const uint64_t before = std::exchange(truncated, truncation.count());
            if (before == 0 && truncated != 0 && sockets.hardwareTimestamps()) {
                std::fprintf(stderr, "[ptpd] packets arrive cut short: on a Compute Module 5 "
                                     "they are the requests of slaves that send PTP 2.1, which "
                                     "get no answer (in linuxptp, set ptp_minor_version 0)\n");
            }
        }
        if (statusFile) {
            PortStatus status = grandmaster.status();
            status.truncatedPackets = truncated;
            statusFile->update(status, now);
        }
        std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    if (statusFile) {
        PortStatus status = grandmaster.status();
        status.role = PortRole::Stopped;
        status.inCharge.reset();
        status.truncatedPackets = truncated;
        statusFile->write(status, std::chrono::steady_clock::now());
    }
    std::printf("[ptpd] stopped\n");
    return 0;
}
