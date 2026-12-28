/// @file SinkFollow.h
/// @brief Whether a receive stream follows what a source announces.

#pragma once

#include "Driver/SDPParser.h"
#include "NetworkEngine/SinkAudio.h"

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
///   Unchanged   - same source, identical transport, channel count and PTP
///                 domain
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
                   stored.numChannels == announced.numChannels &&
                   stored.ptpDomain == announced.ptpDomain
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

/// Whether `one` says of a session what `known` said: whose it is and how to
/// receive it, whatever its version. Next to a source that a controller chose
/// for `known` the sender's own is not looked at.
inline bool isSameDescription(const SDPSession& known, const SDPSession& one) {
    return sameOrigin(known, one) && known.numChannels == one.numChannels &&
           known.ptpDomain == one.ptpDomain &&
           (known.sourceChosen ? sameTransport(known, asFollowedBy(known, one))
                               : sameTransport(known, one));
}

/// How long a silent stream waits for its own session when that has been
/// announced since the silence began: the sender is alive and the audio may be
/// on its way. A device that starts announces itself first and sends once its
/// PTP clock has locked, which takes tens of seconds, and most repeat their
/// announcements every 30 s: a minute covers either, and a longer one would
/// only be more silence next to a session that has audio.
inline constexpr std::chrono::seconds kSinkWaitsForItsOwn{60};

/// How long until a session that was left for its silence may be tried again
/// though nothing new is known of it. Whether there is audio again in a group
/// can only be known by joining it. The least interval RFC 2974 sec 3.1 has
/// between two announcements.
inline constexpr std::chrono::seconds kSinkTriesAgainAfter{300};

/// Whether a stream follows its sender, and where to: one for each stream. A
/// host may announce several sessions of one name, and one that restarts may
/// announce the same under another id, beside the old one, which nobody
/// withdrew.
///
///   - Its own session, which is the one of its o= line, is followed at once
///     when its description changes. An id of 0 names no session, so such a
///     stream has none of its own and goes by its packets.
///   - While packets arrive it goes to no other address, announced or not.
///   - When its own was announced and is not any more, it goes to another one as
///     soon as no packets arrive. So does a stream that does not listen, which
///     has none to judge by.
///   - Otherwise it goes once it has listened in vain for kSinkSilentAfter, to
///     what was announced since. That counts from when the sender was heard
///     again after the last packet: a host that hears neither packets nor
///     announcements has lost its network and not its sender. When its own
///     session has been announced since too, it is kSinkWaitsForItsOwn.
///   - What was announced when somebody pointed the stream elsewhere does not
///     take it back until it says something else.
///   - A session it left silent is not gone back to until something is new:
///     packets came, or that session changed, or ended and is there again, or
///     its own ended, or kSinkTriesAgainAfter has passed.
///
/// What is given is for the caller to try, and moved() for it to call when that
/// worked.
class SinkFollower {
public:
    using TimePoint = SinkAudio::TimePoint;

    /// The follower of a stream that somebody pointed at `stored`, from
    /// `before`, with these announced: none of them is what was wanted.
    static SinkFollower pointedByHand(const SDPSession& before, const SDPSession& stored,
                                      const std::vector<AnnouncedSession>& announced) {
        SinkFollower follower;
        if (!isSameDescription(stored, before)) follower.setAside_.push_back(before);
        follower.isOwnUnheard_ = !sameOrigin(before, stored);
        const Heard heard = sort(stored, announced);
        for (const auto* part : {&heard.own, &heard.others}) {
            for (const AnnouncedSession* one : *part) follower.setAside_.push_back(*one);
        }
        if (!heard.own.empty() || isTaken(stored, heard)) follower.isOwnUnheard_ = false;
        return follower;
    }

    /// What to go to, the best first, and nothing to stay. `announced` is all
    /// that is announced now; what is of others does no harm.
    std::vector<SDPSession> next(const SDPSession& stored,
                                 const std::vector<AnnouncedSession>& announced,
                                 const SinkAudio& audio, TimePoint now) {
        const Heard heard = sort(stored, announced);
        const bool hasOwn = stored.sessionID != 0;
        const bool isThere = !heard.own.empty() || !heard.taken.empty();
        forgetWhatChanged(heard);
        if (isOwnUnheard_ && isThere) {
            // What it was pointed with may be the second leg of a pair, of which
            // SAP gives the first, in the same version: nothing has changed.
            for (const AnnouncedSession* one : heard.own) {
                if (one->sessionVersion == stored.sessionVersion) setAside_.push_back(*one);
            }
            isOwnUnheard_ = false;
        }
        wasThere_ = wasThere_ || (hasOwn && isThere);
        if (audio.state == SinkAudio::State::Arriving) left_.clear();
        noteSender(stored, announced, audio);

        // Its own first. With two descriptions of it announced, one of them the
        // one it takes, nothing tells which is the later.
        std::vector<const AnnouncedSession*> wanted;
        if (!isTaken(stored, heard)) {
            for (const AnnouncedSession* one : heard.own) {
                if (!isSetAside(*one)) wanted.push_back(one);
            }
            std::stable_sort(wanted.begin(), wanted.end(), isLater);
        }

        std::vector<const AnnouncedSession*> others;
        for (const AnnouncedSession* one : heard.others) {
            // The packets for one address are those of what is announced there.
            const bool isInPlace = !isThere &&
                                   one->connectionAddress == stored.connectionAddress &&
                                   one->port == stored.port;
            if (!isSetAside(*one) &&
                (isInPlace || mayGoTo(*one, heard, audio, now, hasOwn && !isThere))) {
                others.push_back(one);
            }
        }
        std::stable_sort(others.begin(), others.end(),
                         [&](const AnnouncedSession* a, const AnnouncedSession* b) {
                             const TimePoint leftA = whenLeft(*a);
                             const TimePoint leftB = whenLeft(*b);
                             return leftA != leftB ? leftA < leftB : isLater(a, b);
                         });
        wanted.insert(wanted.end(), others.begin(), others.end());

        std::vector<SDPSession> given;
        for (const AnnouncedSession* one : wanted) given.push_back(asFollowedBy(stored, *one));
        return given;
    }

    /// The stream takes `taken` now, which next() gave, and `before` no more.
    void moved(const SDPSession& before, const SDPSession& taken, TimePoint now) {
        // What somebody chose ends with the session it was.
        if (before.sessionID == 0 || !sameOrigin(before, taken)) setAside_.clear();
        left_.erase(std::remove_if(left_.begin(), left_.end(),
                                   [&](const Left& one) {
                                       return isSameDescription(one.session, before) ||
                                              isSameDescription(one.session, taken);
                                   }),
                    left_.end());
        left_.push_back({before, now});
    }

private:
    /// What is announced under the name of a stream by its host.
    struct Heard {
        std::vector<const AnnouncedSession*> taken;  ///< what the stream takes as it is
        std::vector<const AnnouncedSession*> own;    ///< its own session, otherwise described
        std::vector<const AnnouncedSession*> others;
    };

    struct Left {
        SDPSession session;
        TimePoint at;
    };

    static Heard sort(const SDPSession& stored, const std::vector<AnnouncedSession>& announced) {
        Heard heard;
        for (const AnnouncedSession& one : announced) {
            const SinkFollowDecision is = evaluateSinkFollow(stored, one);
            if (is == SinkFollowDecision::Unchanged) {
                heard.taken.push_back(&one);
            } else if (is == SinkFollowDecision::Follow) {
                const bool isOwn = stored.sessionID != 0 && sameOrigin(stored, one);
                (isOwn ? heard.own : heard.others).push_back(&one);
            }
        }
        return heard;
    }

    /// Whether its own session is announced as the stream takes it.
    static bool isTaken(const SDPSession& stored, const Heard& heard) {
        return std::any_of(heard.taken.begin(), heard.taken.end(),
                           [&](const AnnouncedSession* one) { return sameOrigin(stored, *one); });
    }

    static bool isLater(const AnnouncedSession* a, const AnnouncedSession* b) {
        return a->lastHeard > b->lastHeard;
    }

    template <typename Predicate>
    static bool isAny(const Heard& heard, Predicate isWanted) {
        for (const auto* part : {&heard.taken, &heard.own, &heard.others}) {
            for (const AnnouncedSession* one : *part) {
                if (isWanted(*one)) return true;
            }
        }
        return false;
    }

    /// Lets go of what says something else now, and of what was left and is not
    /// announced any more. With an id of 0 nothing tells a session that changed
    /// from another one, so what has that stays.
    void forgetWhatChanged(const Heard& heard) {
        const auto isSaid = [&](const SDPSession& known) {
            return isAny(heard, [&](const SDPSession& one) { return isSameDescription(known, one); });
        };
        const auto isAnnounced = [&](const SDPSession& known) {
            return isAny(heard, [&](const SDPSession& one) { return sameOrigin(known, one); });
        };
        setAside_.erase(std::remove_if(setAside_.begin(), setAside_.end(),
                                       [&](const SDPSession& known) {
                                           return known.sessionID != 0 && isAnnounced(known) &&
                                                  !isSaid(known);
                                       }),
                        setAside_.end());
        left_.erase(std::remove_if(left_.begin(), left_.end(),
                                   [&](const Left& one) {
                                       return one.session.sessionID != 0 && !isSaid(one.session);
                                   }),
                    left_.end());
    }

    /// Keeps when the sender was first heard after the last packet, whatever it
    /// announced.
    void noteSender(const SDPSession& stored, const std::vector<AnnouncedSession>& announced,
                    const SinkAudio& audio) {
        if (audio.state != SinkAudio::State::Waiting && audio.state != SinkAudio::State::Silent) {
            return;
        }
        if (silentSince_ != audio.silentSince) {
            silentSince_ = audio.silentSince;
            senderHeard_.reset();
        }
        if (senderHeard_) return;
        for (const AnnouncedSession& one : announced) {
            if (one.originAddress == stored.originAddress && one.lastHeard > audio.silentSince) {
                senderHeard_ = std::min(senderHeard_.value_or(one.lastHeard), one.lastHeard);
            }
        }
    }

    /// Whether to leave for `other`. `isGone`: the stream has a session of its
    /// own, and it is not announced.
    bool mayGoTo(const AnnouncedSession& other, const Heard& heard, const SinkAudio& audio,
                 TimePoint now, bool isGone) const {
        if (audio.state == SinkAudio::State::Arriving) return false;
        if (audio.state != SinkAudio::State::Silent) return isGone && wasThere_;
        if (!senderHeard_ || other.lastHeard <= audio.silentSince) return false;
        const auto isSince = [&](const AnnouncedSession* one) {
            return one->lastHeard > audio.silentSince;
        };
        const bool isAlive = std::any_of(heard.taken.begin(), heard.taken.end(), isSince) ||
                             std::any_of(heard.own.begin(), heard.own.end(), isSince);
        if (now - *senderHeard_ < (isAlive ? kSinkWaitsForItsOwn : kSinkSilentAfter)) return false;
        const Left* before = leftAs(other);
        return isGone || before == nullptr || now - before->at >= kSinkTriesAgainAfter;
    }

    bool isSetAside(const SDPSession& one) const {
        return std::any_of(setAside_.begin(), setAside_.end(), [&](const SDPSession& known) {
            return isSameDescription(known, one);
        });
    }

    const Left* leftAs(const SDPSession& one) const {
        for (const Left& known : left_) {
            if (isSameDescription(known.session, one)) return &known;
        }
        return nullptr;
    }

    TimePoint whenLeft(const SDPSession& one) const {
        const Left* known = leftAs(one);
        return known == nullptr ? TimePoint::min() : known->at;
    }

    /// Its own session has been announced.
    bool wasThere_{false};
    /// Somebody pointed it, and its own session has not been announced yet.
    bool isOwnUnheard_{false};
    std::vector<SDPSession> setAside_;  ///< announced when somebody pointed it
    std::vector<Left> left_;            ///< silent, and left for another
    std::optional<TimePoint> silentSince_;
    std::optional<TimePoint> senderHeard_;  ///< first since silentSince_
};

} // namespace AES67
