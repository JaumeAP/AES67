/// @file StreamAdmission.h
/// @brief Whether a stream is admitted, given the settings of the device.

#pragma once

#include "Driver/SDPParser.h"
#include "Profiles/CompatibilityProfile.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace AES67 {

/// What the answers depend on besides the stream.
struct AdmissionSettings {
    double sampleRate{48000.0};
    CompatibilityProfileKind profile{CompatibilityProfileKind::AES67};
    /// How many channels of each direction the user selected, 0 for no limit.
    uint32_t usableRxChannels{128};
    uint32_t usableTxChannels{128};
    bool ignoreRefClockMismatch{false};
};

/// The three questions a stream is asked. A new one is asked all three, one
/// that moves and keeps its channels the first and the last. Each answer that is
/// no says why in `errorOut`, when given. Nothing is started here.
class StreamAdmission {
public:
    explicit StreamAdmission(const AdmissionSettings& settings) : settings_(settings) {}

    /// Whether the device can carry the format, and send or listen there.
    bool canCarry(const SDPSession& sdp, bool isTransmit, std::string* errorOut) const;

    /// Whether there are channels left for one more stream of this width, with
    /// `freeChannels` device channels unassigned and `inUse` in its direction.
    bool hasRoomFor(uint16_t numChannels, bool isTransmit, size_t freeChannels, uint32_t inUse,
                    std::string* errorOut) const;

    /// Whether its clock agrees with `grandmaster`, empty for none yet.
    bool sharesClock(const SDPSession& sdp, const std::string& grandmaster,
                     std::string* errorOut) const;

private:
    bool validateSampleRate(const SDPSession& sdp, std::string* errorOut) const;
    /// The channel count and the packet time have to fit in one Ethernet
    /// frame together (NetworkEngine/RTP/PacketBudget.h). Checked before any
    /// socket opens, in both directions: RTPReceiver drops a packet over
    /// the frame size, so a stream that cannot be sent whole is one nobody
    /// could receive either.
    static bool validatePacketBudget(const SDPSession& sdp, std::string* errorOut);
    static bool validateNetworkConfig(const SDPSession& sdp, std::string* errorOut);

    AdmissionSettings settings_;
};

} // namespace AES67
