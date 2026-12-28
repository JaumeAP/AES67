//
// GrandmasterConfig.h
// AES67 Linux PTP daemon
// What the daemon was asked to be, as plain data.
//
// Split out of Grandmaster.h, which reaches PhcClock.h and PtpSockets.h and
// so only compiles on Linux. The settings themselves are numbers and strings
// and nothing else, and keeping them here is what lets the command line that
// fills them in (Options.h) be read and tested on the machine the code is
// written on -- the same split PtpWire.cpp already has, for the same reason.
//
#pragma once

#include <cstdint>
#include <string>

namespace AES67::LinuxPtpd {

struct GrandmasterConfig {
    std::string interfaceName = "eth0";
    /// Which of Presets.h the profile, priority1 and the lock window are of.
    std::string presetName = "default";
    /// The name of a profile in packages/aes67-profiles: "aes67",
    /// "aes67-tight" or "default1588". The five numbers it fixes are not
    /// repeated here. Not "gptp": it measures the peer delay, and this port
    /// does the end-to-end one only.
    std::string profileName = "aes67";
    uint8_t priority1 = 128;
    uint8_t priority2 = 128;
    /// Inside this the clock counts as being on the pulse.
    int64_t lockWindowNs = 100;
    int16_t currentUtcOffset = 37;
    /// How long to wait for the time a Sync left. The NIC of most machines
    /// answers at once; the CM5's, over a slow bus, takes its time.
    int txTimeoutMs = 200;
    /// How long a message is between the wire and the place where it is
    /// stamped, coming in and going out (IEEE 1588-2008 sec 7.3.4.2). A
    /// constant of the hardware; zero leaves the timestamps as they are.
    int64_t ingressLatencyNs = 0;
    int64_t egressLatencyNs = 0;
    bool verbose = false;
};

}  // namespace AES67::LinuxPtpd
