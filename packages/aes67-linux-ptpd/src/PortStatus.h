//
// PortStatus.h
// AES67 Linux PTP daemon
// What the daemon says about itself, for the log and for the status file.
//
#pragma once

#include "NetworkEngine/PTP/PTPProtocolTypes.h"
#include "ReferenceLoop.h"

#include <cstdint>
#include <optional>
#include <string>

namespace AES67::LinuxPtpd {

enum class PortRole {
    NoLink,     ///< the interface is down or has no carrier
    Listening,  ///< finding out who else is there; nothing sent yet
    Master,
    Passive,  ///< a better master is in charge; nothing sent
    Stopped,  ///< the daemon has ended
};

const char* nameOf(PortRole role);

/// Counters rather than rates: a rate hides a gap, and a gap is the thing
/// worth seeing.
struct PortCounters {
    uint64_t announces = 0;
    uint64_t syncs = 0;                 ///< with their Follow_Up
    uint64_t syncsWithoutFollowUp = 0;  ///< no stamp came back, or not sent
    uint64_t delayResponses = 0;
    uint64_t malformed = 0;
    uint64_t unstampedRequests = 0;  ///< Delay_Req that cannot be answered
    uint64_t peerDelayRequests = 0;  ///< of a mechanism this port does not do
};

struct PortStatus {
    PortRole role = PortRole::NoLink;
    std::string interfaceName;
    std::string presetName;
    std::string profileName;
    uint8_t domain = 0;
    uint8_t priority1 = 0;
    uint8_t clockClass = 0;  ///< announced, or that would be
    std::string clockName;
    bool hardwareTimestamps = false;
    /// It stopped being the master because its Syncs did not go out or got no
    /// transmit timestamp, and none has got one since: why it may be passive
    /// under a worse one.
    bool syncsFailing = false;
    PTPClockIdentity clockIdentity;
    /// What the grandmaster in charge announces: this one, the better one it
    /// gives way to, or nobody while there is no telling.
    std::optional<PTPAnnounceData> inCharge;
    ReferenceStatus reference;
    PortCounters counters;
    /// Received by this machine since the daemon started: TruncationWatch.h.
    uint64_t truncatedPackets = 0;
};

}  // namespace AES67::LinuxPtpd
