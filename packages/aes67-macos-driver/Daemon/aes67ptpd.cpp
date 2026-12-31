//
// aes67ptpd.cpp
// AES67 macOS Driver
//
// The host's PTP engine, as one process. It runs a PTPSlave and publishes
// offset, path delay and lock state on a Unix-domain socket
// (Shared/PTPServiceProtocol.h); it holds no audio state and knows nothing
// about the driver.
//
// Not a privilege workaround: on macOS 26.6.2 an unprivileged process binds
// UDP 319 and 320 fine (measured). What this buys is one engine per host
// rather than one per process -- alive across coreaudiod restarts and plugin
// reloads, readable by the plugin and the Manager app at the same time, and
// exercisable on its own. Running it as a LaunchDaemon is about lifecycle,
// not about root.
//
// Usage:
//   aes67ptpd [--interface <name>] [--domain 0] [--socket /var/run/aes67ptpd.sock]
//             [--mechanism e2e|p2p] [--delay-req-ms 1000] [--verbose]
//

#include <pwd.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <iostream>
#include <optional>
#include <string>
#include <thread>

#include "NetworkEngine/PTP/PTPService.h"
#include "NetworkEngine/PTP/PTPSlave.h"
#include "Shared/ToolOptions.h"

namespace {

std::atomic<bool> g_running{true};

void HandleSignal(int) { g_running.store(false); }

/// Give up root once the socket exists and the PTP ports are bound.
///
/// The daemon needs privilege for exactly two things, both of them done by
/// the time this runs: creating the status socket in /var/run, and opening
/// UDP 319/320 (which on current macOS needs nothing at all). What it does
/// afterwards is parse packets from an unauthenticated multicast group for as
/// long as the machine is up, and that is not work to leave running as root
/// (2026-09-04 audit). The stale-socket unlink at exit stops working after
/// this, which costs nothing: start() unlinks the node it finds, and start()
/// still runs as root.
///
/// Returns false only when the drop was attempted and failed, which is a
/// reason to stop rather than to carry on with more privilege than intended.
bool DropPrivileges(const char* user) {
    if (::geteuid() != 0) return true;  // launched unprivileged; nothing to drop

    const struct passwd* account = ::getpwnam(user);
    if (account == nullptr) {
        std::cerr << "[aes67ptpd] no account '" << user
                  << "' to drop to; refusing to run as root" << '\n';
        return false;
    }
    if (::setgid(account->pw_gid) != 0 || ::setuid(account->pw_uid) != 0) {
        std::cerr << "[aes67ptpd] could not drop to '" << user
                  << "': " << std::strerror(errno) << '\n';
        return false;
    }
    // setuid() is silently a no-op in some failure modes; check rather than
    // assume, since the whole point is not being root any more.
    if (::geteuid() == 0 || ::getuid() == 0) {
        std::cerr << "[aes67ptpd] still root after dropping privileges" << '\n';
        return false;
    }
    return true;
}

void Usage() {
    (void)std::printf(
        "Usage: aes67ptpd [options]\n"
        "  --interface <name>   network interface (default: detected at the start)\n"
        "  --domain <n>         PTP domain (default 0, per AES67)\n"
        "  --socket <path>      status socket (default %s)\n"
        "  --mechanism e2e|p2p  delay mechanism (default e2e)\n"
        "  --delay-req-ms <n>   initial Delay_Req interval (default 1000)\n"
        "  --multicast-loopback receive our own multicast (same-host testing)\n"
        "  --dscp <n>           mark our PTP with this DSCP (default unmarked)\n"
        "  --verbose            log every published status\n",
        AES67::kPTPServiceSocketPath);
}

}  // namespace

namespace {

int run(int argc, char** argv) {
    AES67::PTPSlaveConfig config;
    // The driver's master and slave have the same clock identity, from the same
    // interface, and are ports 1 and 2. A slave does not follow its own port,
    // and this one has to follow that master.
    config.portNumber = 3;
    // Detected at the start, unless --interface names one.
    config.interfaceName.clear();
    std::string socketPath = AES67::kPTPServiceSocketPath;
    bool verbose = false;

    // std::stoi is what this used to read its numbers with, and it stops at
    // the first character that is not a digit without reporting that it did:
    // --domain 0x10 was domain 0, and --dscp 46, was 46. Nothing checked a
    // range either, so a domain outside the byte the wire carries and a DSCP
    // outside the six bits of the field both went through as written.
    for (int i = 1; i < argc; ++i) {
        const std::string flag = argv[i];
        long long number = 0;
        auto next = [&]() -> std::string {
            const char* text = AES67::ToolOptions::value(argc, argv, i);
            if (text == nullptr) std::exit(2);
            return text;
        };
        if (flag == "--interface") {
            config.interfaceName = next();
        } else if (flag == "--domain") {
            // IEEE 1588 carries domainNumber in one octet.
            if (!AES67::ToolOptions::integerOption(argc, argv, i, 0, 255, number)) return 2;
            config.domain = static_cast<int>(number);
        } else if (flag == "--socket") {
            socketPath = next();
        } else if (flag == "--mechanism") {
            const std::string mechanism = next();
            if (mechanism == "p2p") {
                config.delayMechanism = AES67::DelayMechanism::PeerToPeer;
            } else if (mechanism != "e2e") {
                (void)std::fprintf(stderr, "--mechanism takes e2e or p2p\n");
                return 2;
            }
        } else if (flag == "--delay-req-ms") {
            // An interval of zero is a Delay_Req flood at whatever rate the
            // loop can manage, aimed at somebody else's grandmaster.
            if (!AES67::ToolOptions::integerOption(argc, argv, i, 1, 2147483647LL, number)) return 2;
            config.delayReqIntervalMs = static_cast<int>(number);
        } else if (flag == "--dscp") {
            // The queue our PTP travels in. Unmarked by default: on a
            // segment that treats DSCP, PTP left unmarked queues behind
            // the audio it is timing. EF is 46; Dante marks PTP CS7 (56).
            //
            // The field is six bits, so 0..63 -- and -1, which is not a DSCP
            // but the sentinel for "do not mark at all": it is what
            // PTPSlaveConfig::dscp defaults to and what PTPSlaveSockets::open and
            // PTPMaster.cpp:215 test with `>= 0` before setting the option.
            // There is no other way to ask for unmarked on this command line,
            // and std::stoi took it before this range existed.
            if (!AES67::ToolOptions::integerOption(argc, argv, i, -1, 63, number)) return 2;
            config.dscp = static_cast<int>(number);
        } else if (flag == "--multicast-loopback") {
            // Same-host testing: without it the kernel never delivers this
            // slave's Delay_Req to a master in another process on this
            // machine. Off in production, where it is pure noise.
            config.multicastLoopback = true;
        } else if (flag == "--verbose") {
            verbose = true;
        } else if (flag == "--help" || flag == "-h") {
            Usage();
            return 0;
        } else {
            AES67::ToolOptions::unknownOption(flag.c_str());
            Usage();
            return 2;
        }
    }

    // signal() returns the previous handler, which nothing here wants.
    (void)std::signal(SIGINT, HandleSignal);
    (void)std::signal(SIGTERM, HandleSignal);
    // A reader that disappears mid-write must not take the daemon with it.
    (void)std::signal(SIGPIPE, SIG_IGN);

    AES67::PTPServiceServer server(socketPath);
    if (!server.start()) {
        std::cerr << "[aes67ptpd] could not create " << socketPath
                  << " -- another instance running, or not enough privilege"
                  << '\n';
        return 1;
    }

    const std::string named =
        config.interfaceName.empty() ? "the detected interface" : config.interfaceName;
    AES67::PTPSlave slave(config);
    if (!slave.start()) {
        // The usual cause is exactly the one this daemon exists for, so say
        // it plainly rather than leaving a bare failure.
        std::cerr << "[aes67ptpd] PTP slave failed to start on "
                  << named
                  << ". Check the interface name, and that nothing else already"
                     " holds UDP 319/320 on it." << '\n';
        server.stop();
        return 1;
    }

    // Root, if we had it, has done its work: the socket exists and the PTP
    // ports are open.
    if (!DropPrivileges("nobody")) {
        slave.stop();
        server.stop();
        return 1;
    }

    std::cout << "[aes67ptpd] publishing on " << socketPath << " (interface "
              << named << ", domain " << config.domain << ")"
              << '\n';

    while (g_running.load()) {
        AES67::PTPServiceStatus status;
        const AES67::PTPLockedOffset::Reading reading = slave.offset().read();
        const std::optional<int64_t>& deviation = reading.deviationNs;
        status.locked = reading.locked ? 1 : 0;
        status.offsetInDoubt = reading.inDoubt ? 1 : 0;
        status.clockClass = slave.getClockClass();
        status.clockAccuracy = slave.getClockAccuracy();
        status.domain = static_cast<uint8_t>(config.domain);
        status.offsetNs = reading.offsetNs;
        status.deviationKnown = deviation ? 1 : 0;
        status.offsetDeviationNs = deviation.value_or(0);
        status.pathDelayNs = slave.getMeanPathDelayNs();
        status.frequencyDriftPpb = slave.getFrequencyDriftPpb();

        const std::string grandmaster = slave.getGrandmasterID();
        unsigned int octets[8] = {0};
        // Parsed by hand rather than with sscanf's %x, which reports neither
        // overflow nor a field that is not hex. Eight colon-separated bytes.
        bool parsed = true;
        {
            std::size_t at = 0;
            for (int i = 0; i < 8 && parsed; ++i) {
                std::size_t used = 0;
                unsigned long value = 0;
                try {
                    value = std::stoul(grandmaster.substr(at), &used, 16);
                } catch (const std::exception&) {
                    parsed = false;
                    break;
                }
                if (used == 0 || value > 0xFF) { parsed = false; break; }
                octets[i] = static_cast<unsigned int>(value);
                at += used;
                if (i < 7) {
                    if (at >= grandmaster.size() || grandmaster[at] != ':') { parsed = false; break; }
                    ++at;
                }
            }
        }
        if (parsed) {
            for (int i = 0; i < 8; ++i) {
                status.grandmasterIdentity[i] =
                    static_cast<uint8_t>(octets[i] & 0xFF);
            }
        }

        server.publish(status);
        if (verbose) {
            std::cout << "[aes67ptpd] locked=" << static_cast<int>(status.locked)
                      << (reading.inDoubt ? " (in doubt)" : "")
                      << " offset=" << status.offsetNs
                      << "ns deviation="
                      << (deviation ? std::to_string(*deviation) + "ns" : "unknown")
                      << " delay=" << status.pathDelayNs
                      << "ns readers=" << server.clientCount() << '\n';
        }
        std::this_thread::sleep_for(
            std::chrono::milliseconds(AES67::kPTPServiceHeartbeatMs));
    }

    std::cout << "[aes67ptpd] stopping" << '\n';
    slave.stop();
    server.stop();
    return 0;
}

}  // namespace

// Nothing above is allowed to end the process through an uncaught exception:
// that is terminate() with no message and no exit code anyone can act on. A
// daemon that dies says why.
int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const std::exception& e) {
        (void)std::fprintf(stderr, "aes67ptpd: %s\n", e.what());
        return 1;
    } catch (...) {
        (void)std::fprintf(stderr, "aes67ptpd: unknown exception\n");
        return 1;
    }
}

