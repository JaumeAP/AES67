/// @file SinkFollow.h
/// @brief Whether a receive stream follows what a source announces.

#pragma once

#include "Driver/SDPParser.h"

#include <string>

namespace AES67 {

/// The name a session goes by when its own says nothing ("s= ", RFC 4566
/// sec 5.3): where it is sent, "239.1.1.1:5004", with a number from the second
/// one on, "239.1.1.1:5004 (2)".
inline std::string madeUpName(const SDPSession& session, int number = 1) {
    return number < 2 ? session.label() : session.label() + " (" + std::to_string(number) + ")";
}

/// Whether a name has the form madeUpName() gives.
inline bool isMadeUpName(const std::string& name) {
    const std::string place = name.substr(0, name.find(" ("));
    const size_t colon = place.rfind(':');
    return colon != std::string::npos &&
           SDPFields::isIPv4Literal(place.substr(0, colon)) &&
           SDPFields::parseDecimal(place.substr(colon + 1), 65535).has_value();
}

/// Whether a session announced without a name is the one a stream was made
/// from. The stream goes by a made-up name, which nobody announces, so what
/// tells is the o= line: its user name, session id and address are what
/// identifies a session (RFC 4566 sec 5.2). An id of 0 is what a sender that
/// never chose one writes, and identifies nothing.
inline bool isSameNamelessSession(const SDPSession& stored, const SDPSession& announced) {
    return isMadeUpName(stored.sessionName) &&
           announced.sessionID != 0 &&
           stored.sessionID == announced.sessionID &&
           stored.originUsername == announced.originUsername &&
           stored.originAddress == announced.originAddress;
}

/// Whether a receiver of one description takes the other's packets as they
/// are. The channel count is not part of it: no stream here changes that.
inline bool sameTransport(const SDPSession& a, const SDPSession& b) {
    return a.connectionAddress == b.connectionAddress &&
           a.port == b.port &&
           a.payloadType == b.payloadType &&
           a.encoding == b.encoding &&
           a.sampleRate == b.sampleRate &&
           a.ptimeUs == b.ptimeUs &&
           a.framecount == b.framecount &&
           a.sourceFilters == b.sourceFilters;
}

/// Outcome of matching a SAP announcement against one stored receive stream:
///   NotBound            - announcement isn't this sink's source
///   Unchanged           - same source, identical transport: nothing to do
///   ChannelCountChanged - source moved but changed channel count; not
///                         auto-followed (would force a device re-map)
///   Follow              - source moved; re-subscribe to the new transport
enum class SinkFollowDecision { NotBound, Unchanged, ChannelCountChanged, Follow };

inline SinkFollowDecision evaluateSinkFollow(const SDPSession& stored,
                                             const SDPSession& announced) {
    const bool sameSession = announced.isNamed()
        ? stored.sessionName == announced.sessionName
        : isSameNamelessSession(stored, announced);
    if (!sameSession) return SinkFollowDecision::NotBound;
    // The origin address (SDP "o=") has to be known on BOTH sides and
    // match. SAP announcements are unauthenticated multicast: matching on
    // the session name alone lets any host on the network re-point a live
    // receiver at its own multicast group simply by announcing a session
    // with the same name, and the sourceAddress check below never fired
    // because no SDP parse populates that field — only a config reload
    // does (2026-09-04 audit). "o=" is mandatory in a well-formed SDP, so
    // requiring it costs nothing against a real source; SAPListener
    // separately refuses an announcement whose origin disagrees with the
    // host that sent it.
    if (stored.originAddress.empty() || announced.originAddress.empty() ||
        stored.originAddress != announced.originAddress) {
        return SinkFollowDecision::NotBound;
    }
    // Only where sourceAddress is a claim about identity. Next to a
    // filter it is the filter's first address, part of what a source
    // may change and the sink has to follow.
    if (stored.sourceFilters.empty() && announced.sourceFilters.empty() &&
        !stored.sourceAddress.empty() && !announced.sourceAddress.empty() &&
        stored.sourceAddress != announced.sourceAddress) {
        return SinkFollowDecision::NotBound;
    }
    if (sameTransport(stored, announced)) return SinkFollowDecision::Unchanged;
    if (stored.numChannels != announced.numChannels) {
        return SinkFollowDecision::ChannelCountChanged;
    }
    return SinkFollowDecision::Follow;
}

} // namespace AES67
