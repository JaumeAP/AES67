/// @file SinkFollow.h
/// @brief Whether a receive stream follows what a source announces.

#pragma once

#include "Driver/SDPParser.h"

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <utility>
#include <vector>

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

/// The name a stream's sender announces it under, as far as anybody knows: the
/// stream's own unless it was pointed at a session called something else.
inline const std::string& nameOfSender(const SDPSession& stored) {
    return stored.senderName ? *stored.senderName : stored.sessionName;
}

/// Whether the o= lines of two descriptions are of one session: its user name,
/// session id and address identify it, and its version does not (RFC 4566 sec
/// 5.2). An id of 0 is what a sender that never chose one writes, and
/// identifies nothing: it has to be told apart by something else.
inline bool sameOrigin(const SDPSession& a, const SDPSession& b) {
    return a.sessionID == b.sessionID &&
           a.originUsername == b.originUsername &&
           a.originAddress == b.originAddress;
}

/// Whether a session announced without a name is the one a stream is taken
/// from. The stream goes by a name of its own or a made-up one, which nobody
/// announces, so what tells is the o= line.
inline bool isSameNamelessSession(const SDPSession& stored, const SDPSession& announced) {
    const std::string& name = nameOfSender(stored);
    return (stored.senderName ? !SDPFields::isMeaningfulSessionName(name) : isMadeUpName(name)) &&
           announced.sessionID != 0 && sameOrigin(stored, announced);
}

/// Whether a receiver of one description takes the other's packets as they
/// are, given as many channels.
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

/// Whether an announcement came from the host it claims to describe: `sender`
/// is the address its packet came from. Without this, any machine on the
/// network can re-point a live receiver at its own multicast group by
/// announcing a session that borrows the name and origin of a real one
/// (2026-09-04 audit). It does not survive a spoofed source IP, but it removes
/// the case that needs nothing but a socket.
inline bool isFromItsOrigin(const std::string& originAddress, const std::string& sender) {
    return !originAddress.empty() && originAddress == sender;
}
inline bool isFromItsOrigin(const SDPSession& announced, const std::string& sender) {
    return isFromItsOrigin(announced.originAddress, sender);
}

/// What `announced` is for a sink that has `stored`. The source a controller
/// chose is not the sender's to change: the filter goes along to where the
/// sender is now, and stays what it was.
inline SDPSession asFollowedBy(const SDPSession& stored, const SDPSession& announced) {
    SDPSession followed = announced;
    if (!stored.sourceChosen) return followed;
    SDPSession chosen = stored;
    chosen.setDestination(announced.connectionAddress);
    followed.sourceAddress = chosen.sourceAddress;
    followed.sourceFilters = chosen.sourceFilters;
    followed.sourceChosen = true;
    return followed;
}

/// Outcome of matching a SAP announcement against one stored receive stream:
///   NotBound    - announcement isn't this sink's source
///   OtherOrigin - it has the source's name and not its origin: a stranger, or
///                 the source on a new address, and nothing tells which
///   Unchanged   - same source, identical transport and channel count
///   Follow      - the source changed; re-subscribe, or say why not
enum class SinkFollowDecision { NotBound, OtherOrigin, Unchanged, Follow };

inline SinkFollowDecision evaluateSinkFollow(const SDPSession& stored,
                                             const SDPSession& announced) {
    const bool sameSession = announced.isNamed()
        ? nameOfSender(stored) == announced.sessionName
        : isSameNamelessSession(stored, announced);
    if (!sameSession) return SinkFollowDecision::NotBound;
    // The origin address (SDP "o=") has to be known on BOTH sides and
    // match. SAP announcements are unauthenticated multicast: matching on
    // the session name alone lets any host on the network re-point a live
    // receiver at its own multicast group simply by announcing a session
    // with the same name, and the sourceAddress check below never fired
    // because no SDP parse populates that field — only a config reload
    // does (2026-09-04 audit). "o=" is mandatory in a well-formed SDP, so
    // requiring it costs nothing against a real source. That the origin
    // is also the host that sent the announcement is for the caller to
    // check, with isFromItsOrigin(): SAPListener passes on whatever it
    // hears.
    if (stored.originAddress.empty() || announced.originAddress.empty() ||
        stored.originAddress != announced.originAddress) {
        return SinkFollowDecision::OtherOrigin;
    }
    // Only where sourceAddress is a claim about identity. Next to a
    // filter it is the filter's first address, part of what a source
    // may change and the sink has to follow.
    if (stored.sourceFilters.empty() && announced.sourceFilters.empty() &&
        !stored.sourceAddress.empty() && !announced.sourceAddress.empty() &&
        stored.sourceAddress != announced.sourceAddress) {
        return SinkFollowDecision::NotBound;
    }
    return sameTransport(stored, asFollowedBy(stored, announced)) &&
                   stored.numChannels == announced.numChannels
               ? SinkFollowDecision::Unchanged
               : SinkFollowDecision::Follow;
}

/// A session that is announced now, and when it last was.
struct AnnouncedSession : SDPSession {
    AnnouncedSession(SDPSession session, std::chrono::steady_clock::time_point heard = {})
        : SDPSession(std::move(session)), lastHeard(heard) {}
    std::chrono::steady_clock::time_point lastHeard;
};

/// Whether one of these is what the stream takes as it is.
inline bool isAmong(const SDPSession& stored, const std::vector<AnnouncedSession>& announced) {
    return std::any_of(announced.begin(), announced.end(), [&](const SDPSession& one) {
        return evaluateSinkFollow(stored, one) == SinkFollowDecision::Unchanged;
    });
}

/// How long after a packet a stream still counts as receiving.
inline constexpr std::chrono::seconds kSinkHeardFor{1};

/// How long a stream that listens gets no packets before its sender counts as
/// silent. Longer than the 5 s after which RTPReceiver joins its group again:
/// a membership this host lost is mended by then, and is not the sender's
/// silence.
inline constexpr std::chrono::seconds kSinkSilentAfter{6};

/// What the packets say about the session a stream takes.
struct SinkAudio {
    using TimePoint = std::chrono::steady_clock::time_point;
    enum class State {
        NotListening,  ///< so there is nothing to judge by
        Waiting,       ///< none now, and not for long enough to say more
        Arriving,
        Silent,
    };
    State state{State::NotListening};
    /// When Silent: the last packet, or when it began to listen.
    TimePoint silentSince{};

    /// From when it began to listen and when the last packet came, if either did.
    static SinkAudio at(TimePoint now, std::optional<TimePoint> listeningSince,
                        std::optional<TimePoint> lastPacket) {
        if (!listeningSince) return {};
        const bool isHeard = lastPacket && *lastPacket >= *listeningSince;
        const TimePoint since = isHeard ? *lastPacket : *listeningSince;
        if (now - since >= kSinkSilentAfter) return {State::Silent, since};
        return {isHeard && now - since < kSinkHeardFor ? State::Arriving : State::Waiting, {}};
    }
};

/// Whether a stream follows its sender to another session, one for each stream.
/// A host may announce several of one name, and one that restarts may announce
/// the same under another id, beside the old one, which nobody withdrew.
///
///   - Its own session, changed, is followed at once.
///   - While its packets arrive it stays, announced or not.
///   - When its own was announced and is not any more, it goes to another one as
///     soon as no packets arrive. So does a stream that does not listen, which
///     has none to judge by.
///   - When its own is announced, or was not yet, it goes once it listens and
///     has been silent for kSinkSilentAfter: to one announced since then, if
///     its own is announced. A host that hears neither the packets nor any
///     announcement has lost its network and not its sender.
///
/// Between sessions that are all silent it moves once. What was there then is
/// left alone until packets have arrived.
class SinkFollower {
public:
    /// The follower of a stream that somebody pointed at its session: what is
    /// announced beside it now is not what was wanted.
    static SinkFollower pointedByHand() {
        SinkFollower follower;
        follower.isPointed_ = true;
        return follower;
    }

    /// What to go to, the best first, and nothing to stay. `announced` is all
    /// that is announced under the name now; what is of others does no harm.
    std::vector<SDPSession> next(const SDPSession& stored,
                                 const std::vector<AnnouncedSession>& announced,
                                 const SinkAudio& audio) {
        std::vector<AnnouncedSession> others;
        for (const AnnouncedSession& one : announced) {
            if (evaluateSinkFollow(stored, one) == SinkFollowDecision::Follow) {
                others.push_back(one);
            }
        }
        const bool isThere = isAmong(stored, announced);
        if (others.empty() && !isThere) return {};
        wasThere_ = wasThere_ || isThere;

        if (audio.state == SinkAudio::State::Arriving) {
            leftAlone_.clear();
        } else if (isPointed_) {
            leftAlone_ = announced;
        } else {
            leftAlone_.erase(std::remove_if(leftAlone_.begin(), leftAlone_.end(),
                                            [&](const SDPSession& one) {
                                                return !isIn(announced, one);
                                            }),
                             leftAlone_.end());
        }
        isPointed_ = false;

        others.erase(std::remove_if(others.begin(), others.end(),
                                    [&](const AnnouncedSession& other) {
                                        return isThere ? !isBetter(other, audio)
                                                       : !isInstead(stored, other, audio);
                                    }),
                     others.end());
        if (others.empty()) return {};
        leftAlone_ = announced;

        std::stable_sort(others.begin(), others.end(),
                         [&](const AnnouncedSession& a, const AnnouncedSession& b) {
                             const bool isItself = sameOrigin(stored, a);
                             if (isItself != sameOrigin(stored, b)) return isItself;
                             return a.lastHeard > b.lastHeard;
                         });
        // A change of its own that it cannot follow does not send it elsewhere.
        if (sameOrigin(stored, others.front())) return {asFollowedBy(stored, others.front())};
        std::vector<SDPSession> wanted;
        for (const AnnouncedSession& other : others) wanted.push_back(asFollowedBy(stored, other));
        return wanted;
    }

private:
    static bool isIn(const std::vector<AnnouncedSession>& sessions, const SDPSession& one) {
        return std::any_of(sessions.begin(), sessions.end(), [&](const SDPSession& other) {
            return sameOrigin(one, other) && sameTransport(one, other) &&
                   one.numChannels == other.numChannels;
        });
    }

    /// Than its own, which is announced too.
    bool isBetter(const AnnouncedSession& other, const SinkAudio& audio) const {
        return audio.state == SinkAudio::State::Silent && other.lastHeard >= audio.silentSince &&
               !isIn(leftAlone_, other);
    }

    /// Whether to go to `other` when its own is not announced.
    bool isInstead(const SDPSession& stored, const SDPSession& other,
                   const SinkAudio& audio) const {
        if (sameOrigin(stored, other)) return true;
        if (audio.state == SinkAudio::State::Silent) return true;
        if (audio.state != SinkAudio::State::Arriving) return wasThere_;
        // Packets that arrive are its own session's, unless the other one is
        // sent to the same place.
        return stored.connectionAddress == other.connectionAddress && stored.port == other.port;
    }

    /// Its own session has been announced.
    bool wasThere_{false};
    bool isPointed_{false};
    std::vector<AnnouncedSession> leftAlone_;
};

} // namespace AES67
