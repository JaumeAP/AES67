//
// StreamAdmission.cpp
// AES67 macOS Driver
// Whether a stream is admitted, given the settings of the device.
//

#include "NetworkEngine/StreamAdmission.h"

#include "Driver/DebugLog.h"
#include "NetworkEngine/NetworkUtils.h"
#include "NetworkEngine/ProfileAdapter.h"
#include "NetworkEngine/RTP/PacketBudget.h"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace AES67 {

namespace {

/// PTP grandmaster identifiers arrive written every which way —
/// "00-1B-21-AC-B5-4F", "00:1b:21:ac:b5:4f" — so compare them stripped of
/// separators and case. Two spellings of the same clock are the same
/// clock, and refusing a stream over punctuation would be worse than not
/// checking at all.
std::string normalizeGrandmaster(const std::string& id) {
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        if (c == '-' || c == ':' || c == '.') continue;
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    return out;
}

} // namespace

bool StreamAdmission::canCarry(const SDPSession& sdp, bool isTransmit,
                               std::string* errorOut) const {
    if (!validateSampleRate(sdp, errorOut)) return false;
    if (!validatePacketBudget(sdp, errorOut)) return false;
    if (!validateNetworkConfig(sdp, errorOut)) return false;

    // Profile limits last: the checks above are about whether this driver
    // can carry the stream at all, this one is about whether the gear we're
    // pointed at would accept it.
    return CompatibilityProfile::forKind(settings_.profile)
        .validate(describeStream(sdp), isTransmit, errorOut);
}

bool StreamAdmission::hasRoomFor(uint16_t numChannels, bool isTransmit, size_t freeChannels,
                                 uint32_t inUse, std::string* errorOut) const {
    if (numChannels == 0 || numChannels > 128) {
        if (errorOut) {
            *errorOut = "Invalid channel count: " + std::to_string(numChannels) + " (must be 1-128)";
        }
        return false;
    }

    if (numChannels > freeChannels) {
        if (errorOut) {
            *errorOut = "Insufficient channels: need " + std::to_string(numChannels) +
                       ", have " + std::to_string(freeChannels);
        }
        return false;
    }

    // maxTotalChannels is cumulative across every stream in this direction
    // while the profile is active — CompatibilityProfile::validate() can't
    // check it, it only ever sees one SDPSession at a time.
    const auto profile = CompatibilityProfile::forKind(settings_.profile);
    if (profile.maxTotalChannels > 0 && inUse + numChannels > profile.maxTotalChannels) {
        if (errorOut) {
            *errorOut = profile.displayName + ": " + std::to_string(numChannels) +
                       " more channels would bring total " + (isTransmit ? "TX" : "RX") +
                       " usage to " + std::to_string(inUse + numChannels) +
                       ", over its " + std::to_string(profile.maxTotalChannels) + "-channel limit";
        }
        return false;
    }

    // User-configured per-direction cap (DeviceChannelSettings.rx/tx) — same
    // cumulative check as maxTotalChannels above, just driven by the user's
    // own selector instead of the active profile. Checked in addition to, not
    // instead of, the profile limit: whichever is stricter wins.
    const uint32_t usable = isTransmit ? settings_.usableTxChannels : settings_.usableRxChannels;
    if (usable > 0 && inUse + numChannels > usable) {
        if (errorOut) {
            *errorOut = std::to_string(numChannels) + " more channels would bring total " +
                       (isTransmit ? "TX" : "RX") + " usage to " +
                       std::to_string(inUse + numChannels) + ", over the " +
                       std::to_string(usable) + " channels selected for " +
                       (isTransmit ? "output" : "input") + " in ManagerApp";
        }
        return false;
    }

    // The PTP lock is not asked here. The clock of a domain runs because a
    // stream needs it, so a stream refused for want of the lock would never
    // see it come: it is taken, and waits (StreamManager::askForLock).
    return true;
}

bool StreamAdmission::sharesClock(const SDPSession& sdp, const std::string& grandmaster,
                                  std::string* errorOut) const {
    // Two streams on different grandmasters drift, and drift is the kind of
    // fault that sounds like "something is subtly wrong" for hours before
    // anyone finds it.
    if (settings_.ignoreRefClockMismatch || sdp.ptpMasterMAC.empty() || grandmaster.empty() ||
        normalizeGrandmaster(grandmaster) == normalizeGrandmaster(sdp.ptpMasterMAC)) {
        return true;
    }
    if (errorOut) {
        *errorOut = "PTP grandmaster " + sdp.ptpMasterMAC +
                    " differs from the one every current stream uses (" + grandmaster +
                    ") — streams on different grandmasters drift against each other";
    }
    return false;
}

bool StreamAdmission::validateSampleRate(const SDPSession& sdp, std::string* errorOut) const {
    if (std::abs(sdp.sampleRate - settings_.sampleRate) > 0.1) {
        if (errorOut) {
            *errorOut = "Sample rate mismatch: stream=" + std::to_string(static_cast<int>(sdp.sampleRate)) +
                       " Hz, device=" + std::to_string(static_cast<int>(settings_.sampleRate)) + " Hz";
        }
        return false;
    }

    return true;
}

bool StreamAdmission::validatePacketBudget(const SDPSession& sdp, std::string* errorOut) {
    // An encoding the codec does not carry is rejected by the profile check
    // with a better message than this one could give; a zero-length packet
    // is clamped to one frame by the transmitter and receiver alike. Neither
    // is a budget question.
    const size_t bytesPerSample = PacketBudget::bytesPerSample(sdp.encoding);
    const uint32_t frames = PacketBudget::framesPerPacket(sdp.sampleRate, sdp.ptimeUs, sdp.framecount);
    if (bytesPerSample == 0 || frames == 0) return true;

    if (PacketBudget::fits(sdp.numChannels, bytesPerSample, frames)) return true;

    if (errorOut) {
        // Say what would fit, in the terms the stream was described in: the
        // channel count at this packet time, and the packet time at this
        // channel count. A RAVENNA stream is usually fixed in channels and
        // free in packet time, an AES67 one the other way round.
        const uint16_t maxChannels = PacketBudget::maxChannelsPerPacket(bytesPerSample, frames);
        const uint32_t maxFrames = PacketBudget::maxFramesPerPacket(sdp.numChannels, bytesPerSample);
        const uint32_t maxPtimeUs = sdp.sampleRate > 0
            ? static_cast<uint32_t>((static_cast<uint64_t>(maxFrames) * 1000000ULL) / sdp.sampleRate)
            : 0;
        *errorOut = std::to_string(sdp.numChannels) + " channels of " + sdp.encoding + " at " +
                    std::to_string(frames) + " samples per packet is a " +
                    std::to_string(PacketBudget::rtpPacketBytes(sdp.numChannels, bytesPerSample, frames)) +
                    "-byte packet, over the " + std::to_string(PacketBudget::kMaxRtpPacketBytes) +
                    " an Ethernet frame carries: at this packet time up to " +
                    std::to_string(maxChannels) + " channels fit, and for " +
                    std::to_string(sdp.numChannels) + " channels a packet time of at most " +
                    std::to_string(maxPtimeUs) + " us (" + std::to_string(maxFrames) + " samples) does";
    }
    return false;
}

bool StreamAdmission::validateNetworkConfig(const SDPSession& sdp, std::string* errorOut) {
    if (sdp.connectionAddress.empty()) {
        if (errorOut) {
            *errorOut = "Missing multicast IP address";
        }
        return false;
    }

    // Check for valid multicast range (239.x.x.x for AES67), and that it is an
    // address: the socket would take 239.1.1.999 for the broadcast one.
    if (sdp.connectionAddress.substr(0, 4) != "239." ||
        !SDPFields::isIPv4Literal(sdp.connectionAddress)) {
        if (errorOut) {
            *errorOut = "Invalid multicast IP: " + sdp.connectionAddress +
                       " (AES67 requires 239.x.x.x)";
        }
        return false;
    }

    if (sdp.port == 0) {
        if (errorOut) {
            *errorOut = "Invalid port: 0";
        }
        return false;
    }

    // Check multicast routing configuration
    // Get primary ethernet interface for the check
    std::string primaryIface = NetworkUtils::getPrimaryEthernetInterface();

    if (!NetworkUtils::hasMulticastRoute(primaryIface)) {
        if (errorOut) {
            std::string iface = primaryIface.empty() ? "en0" : primaryIface;
            *errorOut = "WARNING: Multicast routing not configured. Audio may not flow.\n"
                       "To fix, run: " + NetworkUtils::getMulticastRouteCommand(iface) + "\n"
                       "Stream will be added but may not receive traffic.";
        }
        // Log warning but don't block stream addition
        AES67_LOG("WARNING: Multicast routing not configured - audio may not flow");
        if (!primaryIface.empty()) {
            AES67_LOGF("Run: %s", NetworkUtils::getMulticastRouteCommand(primaryIface).c_str());
        }
        // Return true to allow stream addition with warning
    }

    return true;
}

} // namespace AES67
