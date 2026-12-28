//
// GrandmasterConfig.h
// AES67 Linux PTP daemon
// What the daemon was asked to be, as plain data.
//
// Apart from Grandmaster.h, so that the command line that fills it in
// (Options.h) knows nothing of the port that reads it.
//
#pragma once

#include "Presets.h"

#include <cstdint>
#include <string>

namespace AES67::LinuxPtpd {

struct GrandmasterConfig {
    std::string interfaceName = "eth0";
    /// The part that can change while the port runs. Under the name of a
    /// preset, with what the command line gave one by one in its place.
    Preset preset = kPresets[0];
    uint8_t priority2 = 128;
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
