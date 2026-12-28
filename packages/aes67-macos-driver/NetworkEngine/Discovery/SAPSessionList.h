//
// SAPSessionList.h
// AES67 macOS Driver
//
// The sessions a SAPListener has heard of, apart from its socket and thread so
// that it can be tested without them.
//
#pragma once

#include "Driver/SDPFields.h"
#include "NetworkEngine/Discovery/FullSessionList.h"
#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/Discovery/SAPSessionTimeout.h"
#include "NetworkEngine/Discovery/SAPSilence.h"
#include "NetworkEngine/Discovery/SessionDirectory.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>

namespace AES67 {

/// What it holds is announced now, or was. A session is announced from when it
/// is heard until one of these, and again as soon as it is heard again:
///
///   - it is withdrawn, or its time is over: then it is not held either;
///   - its host announces another description of it;
///   - its host announces another one that may be there in its place, and has
///     been silent about this one for too long (SAPSilence).
///
/// What is new, and what is there now in place of another that is not, is news.
/// A receiver goes to what is news when it is of the name it goes by, unless
/// what it takes is still announced: see announcedBeside().
///
/// Every case is in the table of TestSAPSessionList.cpp.
class SAPSessionList {
public:
    /// Backstop against a flood of one-shot sessions, whoever they claim to
    /// come from. Expiry is the real mechanism. As many as the directory takes:
    /// a live session pushed out of here is news at its next announcement, and
    /// a stream then tries again a move that could not be made.
    static constexpr size_t kMost = SessionDirectory::kMost;

    /// Files an announcement; a deletion is for withdraw(). Gives whether it is
    /// news. A repeat, which announcers send indefinitely, is not.
    bool take(const SAPAnnouncement& heard) {
        assert(!heard.isDeletion);
        // Here too and not only on reading: the driver never reads the list.
        dropExpired(heard.lastSeen);
        const bool isInstead = giveUpSilent(heard);
        withdrawn_.erase(std::remove_if(withdrawn_.begin(), withdrawn_.end(),
                                        [&](const SAPAnnouncement& deletion) {
                                            return SAPListener::sameSession(deletion, heard);
                                        }),
                         withdrawn_.end());

        const auto existing = std::find_if(
            sessions_.begin(), sessions_.end(),
            [&](const Listed& known) { return SAPListener::sameSession(known.said, heard); });

        if (existing != sessions_.end()) {
            const bool isChanged = existing->said.sessionDescription != heard.sessionDescription;
            const bool isBack = !isChanged && !existing->isAnnounced;
            if (isChanged) overtakeOthers(heard);
            if (isBack) overtakeWhatItWentBackFrom(heard);
            existing->said = heard;
            existing->silence.end(heard.lastSeen);
            existing->isRepeated = true;
            existing->isAnnounced = true;
            return isChanged || isBack || isInstead;
        }
        overtakeOthers(heard);
        if (sessions_.size() >= kMost) {
            sessions_.erase(firstToGo(sessions_, [](const Listed& known) {
                return ListedSession{known.said.sourceAddress, known.isRepeated,
                                     known.said.lastSeen};
            }));
        }
        sessions_.push_back(Listed{heard, SAPSilence(heard.lastSeen)});
        return true;
    }

    /// An explicit goodbye: what it names is gone now, and not after its
    /// timeout. So is what its host had overtaken of the same session, which is
    /// held still when it was changed without being withdrawn: heard once more
    /// it would be taken for the session having come back.
    ///
    /// Gives what a packet of the announcer's would have to say for that:
    ///
    ///   - what ended, as it was announced and marked as a deletion, for whoever
    ///     keeps a list by SessionDirectory::identityOf(): one for each entry,
    ///     and none while its host still announces something of it;
    ///   - what is there in place of what ended, which is news.
    ///
    /// The second copy of a deletion, which goes to each SAP group, names what
    /// is gone already and does nothing.
    std::vector<SAPAnnouncement> withdraw(const SAPAnnouncement& deletion) {
        dropExpired(deletion.lastSeen);
        const auto isThatOne = [&](const SAPAnnouncement& before) {
            return SAPListener::sameSession(before, deletion);
        };
        if (deletion.msgIdHash != 0 &&
            std::any_of(withdrawn_.begin(), withdrawn_.end(), isThatOne)) {
            return {};
        }

        std::vector<Listed> named =
            takeOut([&](const Listed& known) { return isNamedBy(known.said, deletion); });
        if (named.empty()) {
            // The announcement it withdraws was not heard, or is gone already.
            named = takeOut([&](const Listed& known) {
                return isSameOrigin(known.said, deletion) &&
                       known.said.origin.version < deletion.origin.version;
            });
        }
        if (named.empty()) return {};
        std::vector<Listed> gone = takeOut([&](const Listed& known) {
            return !known.isAnnounced &&
                   std::any_of(named.begin(), named.end(), [&](const Listed& one) {
                       return isSameOrigin(known.said, one.said) &&
                              isOneSession(known.said, one.said);
                   });
        });
        gone.insert(gone.end(), std::make_move_iterator(named.begin()),
                    std::make_move_iterator(named.end()));

        if (deletion.msgIdHash != 0) {
            if (withdrawn_.size() >= kMost) withdrawn_.erase(withdrawn_.begin());
            withdrawn_.push_back(deletion);
        }

        std::vector<SAPAnnouncement> told = endedEntries(gone);
        for (const SAPAnnouncement* one : inPlaceOf(gone)) told.push_back(*one);
        return told;
    }

    /// What is announced now, and nothing whose time is over.
    std::vector<SAPAnnouncement> current(std::chrono::steady_clock::time_point now) const {
        const auto allowed = timeout().value();
        std::vector<SAPAnnouncement> announced;
        for (const Listed& known : sessions_) {
            if (known.isAnnounced && now - known.said.lastSeen <= allowed) {
                announced.push_back(known.said);
            }
        }
        return announced;
    }

private:
    struct Listed {
        SAPAnnouncement said;  ///< the last of its packets
        SAPSilence silence;
        bool isRepeated{false};  ///< heard more than once
        bool isAnnounced{true};
    };

    static bool isSameHost(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return a.sourceAddress == b.sourceAddress;
    }

    /// Whether the `o=` lines of the two name one session. An id of 0 names
    /// none, nor does a line that is missing.
    static bool isSameOrigin(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return isSameHost(a, b) && a.origin.hasSessionId() && a.origin == b.origin;
    }

    /// Whether the two are descriptions of one session. With the same line,
    /// version included, and two names they are two: some hosts write one line
    /// for all they send. A session that is renamed has another version. Where
    /// no session is named, the name tells.
    static bool isOneSession(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        if (!isSameHost(a, b) || !(a.origin == b.origin)) return false;
        return a.sessionName == b.sessionName ||
               (a.origin.hasSessionId() && a.origin.version != b.origin.version);
    }

    /// Whether a receiver of the one may be meant to go to the other: another
    /// description of the session, or a session of the same name, which is what
    /// a sender has that chose a new id when it restarted.
    static bool isOneForReceivers(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return isOneSession(a, b) ||
               (isSameHost(a, b) && a.sessionName == b.sessionName &&
                SDPFields::isMeaningfulSessionName(a.sessionName));
    }

    /// Whether the two are one entry of the directory. Without a session id that
    /// is for being at one address and port, whatever their names.
    static bool isOneEntry(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        const auto identityOf = [](const SAPAnnouncement& one) {
            return SessionDirectory::identityOf(one.origin, one.multicastAddress, one.port);
        };
        return isSameHost(a, b) && identityOf(a) == identityOf(b);
    }

    SAPSessionTimeout timeout() const {
        SAPSessionTimeout all;
        for (const Listed& known : sessions_) all.add(known.said.sessionDescription);
        return all;
    }

    void dropExpired(std::chrono::steady_clock::time_point now) {
        const auto allowed = timeout().value();
        sessions_.erase(std::remove_if(sessions_.begin(), sessions_.end(),
                                       [&](const Listed& known) {
                                           return now - known.said.lastSeen > allowed;
                                       }),
                        sessions_.end());
        withdrawn_.erase(std::remove_if(withdrawn_.begin(), withdrawn_.end(),
                                        [&](const SAPAnnouncement& deletion) {
                                            return now - deletion.lastSeen > allowed;
                                        }),
                         withdrawn_.end());
    }

    /// The host announces `heard`, and with that is silent about all else. Gives
    /// whether it was for too long about one that this may be in place of.
    bool giveUpSilent(const SAPAnnouncement& heard) {
        std::optional<std::chrono::steady_clock::time_point> hostSeen;
        for (const Listed& known : sessions_) {
            if (!isSameHost(known.said, heard)) continue;
            hostSeen = std::max(hostSeen.value_or(known.said.lastSeen), known.said.lastSeen);
        }
        if (!hostSeen) return false;
        const auto period = timeout().period();
        bool isAnyGivenUp = false;
        for (Listed& known : sessions_) {
            if (!isSameHost(known.said, heard) || SAPListener::sameSession(known.said, heard)) {
                continue;
            }
            known.silence.goOn(heard.lastSeen - *hostSeen, period);
            if (!known.isAnnounced || !known.silence.isTooLong(period) ||
                known.said.sessionDescription == heard.sessionDescription ||
                (!isOneForReceivers(known.said, heard) && !isOneEntry(known.said, heard))) {
                continue;
            }
            known.isAnnounced = false;
            isAnyGivenUp = true;
        }
        return isAnyGivenUp;
    }

    /// The description is new, so what else its host said of that session is not
    /// what it says now. The same description under another hash is.
    void overtakeOthers(const SAPAnnouncement& heard) {
        for (Listed& known : sessions_) {
            if (known.said.sessionDescription != heard.sessionDescription &&
                isOneSession(known.said, heard)) {
                known.isAnnounced = false;
            }
        }
    }

    /// An old description is announced again. When its `o=` line names a session,
    /// the later one of it has been undone. Otherwise the two may be two sessions
    /// that are both there, and so may those of two names; taken for one they
    /// would each be news in turns.
    void overtakeWhatItWentBackFrom(const SAPAnnouncement& heard) {
        for (Listed& known : sessions_) {
            if (known.said.sessionDescription != heard.sessionDescription &&
                isSameOrigin(known.said, heard) && known.said.sessionName == heard.sessionName) {
                known.isAnnounced = false;
            }
        }
    }

    /// Removes those that are wanted and gives them, in the order of the list.
    template <typename Predicate>
    std::vector<Listed> takeOut(Predicate isWanted) {
        const auto first =
            std::stable_partition(sessions_.begin(), sessions_.end(),
                                  [&](const Listed& known) { return !isWanted(known); });
        std::vector<Listed> taken(std::make_move_iterator(first),
                                  std::make_move_iterator(sessions_.end()));
        sessions_.erase(first, sessions_.end());
        return taken;
    }

    /// Whether the deletion names this one. By the hash when both have one: it
    /// names one version (RFC 2974 sec 5 and 6). Otherwise by the `o=` line that
    /// a deletion carries (sec 6), which names its own version and those before
    /// it, and nothing when its id is 0 or there is no such line.
    static bool isNamedBy(const SAPAnnouncement& known, const SAPAnnouncement& deletion) {
        if (known.msgIdHash != 0 && deletion.msgIdHash != 0) {
            return SAPListener::sameSession(known, deletion);
        }
        return isSameOrigin(known, deletion) && known.origin.version <= deletion.origin.version;
    }

    /// Of what has left the list, one deletion for each entry of the directory
    /// that nothing announced is shown in any more.
    std::vector<SAPAnnouncement> endedEntries(std::vector<Listed>& gone) const {
        // What was announced to the end comes first, and is what is told.
        std::stable_partition(gone.begin(), gone.end(),
                              [](const Listed& one) { return one.isAnnounced; });
        std::vector<SAPAnnouncement> ended;
        for (const Listed& one : gone) {
            const bool isStillSaid =
                std::any_of(sessions_.begin(), sessions_.end(), [&](const Listed& known) {
                    return known.isAnnounced && isOneEntry(known.said, one.said);
                });
            const bool isTold =
                std::any_of(ended.begin(), ended.end(), [&](const SAPAnnouncement& other) {
                    return isOneEntry(other, one.said);
                });
            if (isStillSaid || isTold) continue;
            ended.push_back(one.said);
            ended.back().isDeletion = true;
        }
        return ended;
    }

    /// What is announced in place of what has left the list, for receivers and
    /// for the directory: of each the one heard last.
    std::vector<const SAPAnnouncement*> inPlaceOf(const std::vector<Listed>& gone) const {
        std::vector<const SAPAnnouncement*> found;
        const auto addLast = [&](auto isInPlace) {
            const Listed* last = nullptr;
            for (const Listed& known : sessions_) {
                if (known.isAnnounced && isInPlace(known.said) &&
                    (last == nullptr || known.said.lastSeen > last->said.lastSeen)) {
                    last = &known;
                }
            }
            if (last != nullptr &&
                std::find(found.begin(), found.end(), &last->said) == found.end()) {
                found.push_back(&last->said);
            }
        };
        for (const Listed& one : gone) {
            if (one.isAnnounced) {
                addLast([&](const SAPAnnouncement& known) {
                    return isOneForReceivers(known, one.said);
                });
            }
            // What overtook this one is shown in its entry already, unless that
            // is at another address: there the entry goes on showing this one.
            addLast([&](const SAPAnnouncement& known) {
                return isOneEntry(known, one.said) &&
                       (one.isAnnounced || !isOneForReceivers(known, one.said));
            });
        }
        return found;
    }

    std::vector<Listed> sessions_;
    /// The deletions with a hash that removed something, until what they name is
    /// announced again.
    std::vector<SAPAnnouncement> withdrawn_;
};

} // namespace AES67
