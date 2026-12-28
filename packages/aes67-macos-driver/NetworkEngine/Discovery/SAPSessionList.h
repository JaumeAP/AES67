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
#include "NetworkEngine/Discovery/SessionDirectory.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstddef>
#include <iterator>
#include <utility>
#include <vector>

namespace AES67 {

class SAPSessionList {
public:
    /// Backstop against a flood of one-shot sessions, whoever they claim to
    /// come from. Expiry is the real mechanism. As many as the directory takes:
    /// a live session pushed out of here is news at its next announcement, and
    /// a stream then tries again a move that could not be made.
    static constexpr size_t kMost = SessionDirectory::kMost;

    /// Files an announcement; a deletion is for withdraw(). Gives whether it is
    /// news. A repeat, which announcers send indefinitely, is not: the
    /// description that is listed, whose time was not over, and the last one
    /// its host sent of that session. One that changes and changes back is
    /// announced under two hashes (RFC 2974 sec 5), and its first description
    /// is listed still: that one was overtaken, and stays so when the second is
    /// withdrawn or expires.
    ///
    /// A host may also leave a session without withdrawing it, for another one
    /// of its name. It cannot be told from two that are both there until the
    /// host has been silent about the first for too long (sapSilenceLimit()).
    /// Then that one is overtaken too, and the other is news, once: a receiver
    /// goes by the name.
    ///
    /// Every case is in the table of TestSAPSessionList.cpp.
    bool take(const SAPAnnouncement& heard) {
        assert(!heard.isDeletion);
        // Here too and not only on reading: the driver never reads the list.
        dropExpired(heard.lastSeen);
        const bool isInstead = giveUpSilent(heard);

        const auto existing =
            std::find_if(sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& known) {
                return SAPListener::sameSession(known, heard);
            });

        if (existing != sessions_.end()) {
            const bool isNews = existing->sessionDescription != heard.sessionDescription ||
                                isBackAgain(*existing) ||
                                (isInstead && !existing->isOvertaken);
            const bool isOvertaken = !isNews && existing->isOvertaken;
            const bool isReplaced = !isNews && existing->isReplaced;
            const auto passed = heard.lastSeen - existing->lastSeen;
            const auto interval = passed < kOneAnnouncement ? existing->interval : passed;
            if (isNews) overtakeOthers(heard);
            // Refreshing lastSeen is what keeps a session from expiring.
            *existing = heard;
            existing->isRepeat = true;  // in the list: heard more than once
            existing->isOvertaken = isOvertaken;
            existing->isReplaced = isReplaced;
            existing->interval = interval;
            return isNews;
        }
        overtakeOthers(heard);
        const auto interval = intervalBefore(heard);
        if (sessions_.size() >= kMost) {
            sessions_.erase(firstToGo(
                sessions_, [](const SAPAnnouncement& known) { return known.isRepeat; }));
        }
        sessions_.push_back(heard);
        sessions_.back().interval = interval;
        return true;
    }

    /// An explicit goodbye: what it names is gone now, and not after its
    /// timeout. So is what its host had overtaken of the same session, which is
    /// listed still when it was changed without being withdrawn: with only the
    /// newest gone, whoever reads this list would go back to an older one.
    ///
    /// Gives what ended with that, as it was announced and marked as a
    /// deletion, for whoever keeps a list by SessionDirectory::identityOf():
    /// one for each entry, the last that was said of it, and none while its
    /// host still says something of it.
    std::vector<SAPAnnouncement> withdraw(const SAPAnnouncement& deletion) {
        dropExpired(deletion.lastSeen);
        std::vector<SAPAnnouncement> named = takeOut(
            [&](const SAPAnnouncement& known) { return isNamedBy(known, deletion); });
        if (named.empty()) {
            // The announcement it withdraws was not heard, or is gone already.
            named = takeOut(
                [&](const SAPAnnouncement& known) { return isOlderVersion(known, deletion); });
        }
        std::vector<SAPAnnouncement> gone = takeOut([&](const SAPAnnouncement& known) {
            return known.isOvertaken && known.origin.hasSessionId() &&
                   std::any_of(named.begin(), named.end(), [&](const SAPAnnouncement& one) {
                       return isOneSession(known, one);
                   });
        });
        gone.insert(gone.end(), named.begin(), named.end());
        return endedEntries(std::move(gone));
    }

    /// What is still announced. Swept here as well as in take(), so that a
    /// caller is never handed a session that has already timed out, also when
    /// nothing has been heard since.
    const std::vector<SAPAnnouncement>& current(std::chrono::steady_clock::time_point now) {
        dropExpired(now);
        return sessions_;
    }

private:
    /// Two packets of a session that are closer than this are one announcement,
    /// which some hosts send to each SAP group, and tell nothing of how often
    /// it is made.
    static constexpr std::chrono::seconds kOneAnnouncement{1};

    /// Whether the two are one session of one host. A session id of 0 names
    /// none, nor does a missing `o=` line, and there the name has to be the
    /// same too: "Mic 2" says nothing about "Mic 1".
    static bool isOneSession(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return a.sourceAddress == b.sourceAddress && a.origin == b.origin &&
               (a.origin.hasSessionId() || a.sessionName == b.sessionName);
    }

    /// Whether a receiver of the one may be meant to go to the other, both being
    /// of one host: another description of the session, or a session of the same
    /// name, which is what a sender has that chose a new id when it restarted.
    static bool isOneForReceivers(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return isOneSession(a, b) ||
               (a.sourceAddress == b.sourceAddress && a.sessionName == b.sessionName &&
                SDPFields::isMeaningfulSessionName(a.sessionName));
    }

    SAPSessionTimeout timeout() const {
        SAPSessionTimeout all;
        for (const SAPAnnouncement& session : sessions_) all.add(session.sessionDescription);
        return all;
    }

    void dropExpired(std::chrono::steady_clock::time_point now) {
        const auto allowed = timeout().value();
        sessions_.erase(std::remove_if(sessions_.begin(), sessions_.end(),
                                       [&](const SAPAnnouncement& session) {
                                           return now - session.lastSeen > allowed;
                                       }),
                        sessions_.end());
    }

    /// The host announces `heard`: what may be there in its place, and what it
    /// has been silent about for too long, counts no longer as announced. Gives
    /// whether that left receivers without what they went by.
    bool giveUpSilent(const SAPAnnouncement& heard) {
        const auto period = timeout().period();
        bool isAnyGivenUp = false;
        for (SAPAnnouncement& known : sessions_) {
            if (known.sourceAddress != heard.sourceAddress ||
                known.sessionDescription == heard.sessionDescription) {
                continue;
            }
            const auto interval = known.interval.count() > 0 ? known.interval : period;
            if (heard.lastSeen - known.lastSeen <= sapSilenceLimit(interval)) continue;
            if (!known.isOvertaken && isOneForReceivers(known, heard)) {
                known.isOvertaken = true;
                isAnyGivenUp = true;
            }
            if (isOneEntry(known, heard)) known.isReplaced = true;
        }
        return isAnyGivenUp;
    }

    /// The interval that a session starts with: that of what it came in place
    /// of, the longest if there are several, or 0. A sender does not go slower
    /// for changing what it says.
    std::chrono::steady_clock::duration intervalBefore(const SAPAnnouncement& heard) const {
        std::chrono::steady_clock::duration interval{0};
        for (const SAPAnnouncement& known : sessions_) {
            if (isOneForReceivers(known, heard)) interval = std::max(interval, known.interval);
        }
        return interval;
    }

    /// Removes those that are wanted and gives them, in the order of the list.
    template <typename Predicate>
    std::vector<SAPAnnouncement> takeOut(Predicate isWanted) {
        const auto first = std::stable_partition(
            sessions_.begin(), sessions_.end(),
            [&](const SAPAnnouncement& known) { return !isWanted(known); });
        std::vector<SAPAnnouncement> taken(std::make_move_iterator(first),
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
        return known.origin.hasSessionId() && isOneSession(known, deletion) &&
               known.origin.version <= deletion.origin.version;
    }

    /// Of what has left the list, one deletion for each entry of the directory
    /// that nothing listed is shown in any more.
    std::vector<SAPAnnouncement> endedEntries(std::vector<SAPAnnouncement> gone) const {
        // What the entry shows comes first, so that it is the one that is kept.
        std::stable_partition(gone.begin(), gone.end(),
                              [](const SAPAnnouncement& one) { return !one.isReplaced; });
        std::vector<SAPAnnouncement> ended;
        for (SAPAnnouncement& one : gone) {
            const bool isStillSaid = std::any_of(
                sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& known) {
                    return !known.isReplaced && isOneEntry(known, one);
                });
            const bool isTold =
                std::any_of(ended.begin(), ended.end(),
                            [&](const SAPAnnouncement& other) { return isOneEntry(other, one); });
            if (isStillSaid || isTold) continue;
            one.isDeletion = true;
            one.isRepeat = false;
            ended.push_back(std::move(one));
        }
        return ended;
    }

    /// Whether `known` is an earlier version of the session in the `o=` line of
    /// a deletion. Not one of the same version: that is what comes after it from
    /// a sender that counts none, when this is a second copy of the deletion.
    static bool isOlderVersion(const SAPAnnouncement& known, const SAPAnnouncement& deletion) {
        return known.origin.hasSessionId() && isOneSession(known, deletion) &&
               known.origin.version < deletion.origin.version;
    }

    /// Whether the two, of one host, are one entry of the directory. Without a
    /// session id that is for being at one address and port, whatever their
    /// names.
    static bool isOneEntry(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        const auto identityOf = [](const SAPAnnouncement& one) {
            return SessionDirectory::identityOf(one.origin, one.multicastAddress, one.port);
        };
        return a.sourceAddress == b.sourceAddress && identityOf(a) == identityOf(b);
    }

    /// `heard` is news, so what else its host said of that session, or of that
    /// entry of the directory, is not what it says now. The same description
    /// under another hash is.
    void overtakeOthers(const SAPAnnouncement& heard) {
        for (SAPAnnouncement& known : sessions_) {
            if (known.sessionDescription == heard.sessionDescription) continue;
            if (isOneSession(known, heard)) known.isOvertaken = true;
            if (isOneEntry(known, heard)) known.isReplaced = true;
        }
    }

    /// Whether the host, announcing this one again, has gone back to it. Of a
    /// session with an id it has: the other description was of the same one.
    /// Without, or when the other is a session of its own, that one may be there
    /// as well. While it is announced, the two are taken for two that are both
    /// there, or they would each be news in turns. Once it is gone or given up,
    /// the first of the others to be heard has its place.
    bool isBackAgain(const SAPAnnouncement& known) const {
        const auto isAnnounced = [&](auto isThatOne) {
            return std::any_of(
                sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& other) {
                    return other.sessionDescription != known.sessionDescription && isThatOne(other);
                });
        };
        const bool isOfOneSession =
            known.origin.hasSessionId() && isAnnounced([&](const SAPAnnouncement& other) {
                return !other.isOvertaken && isOneSession(other, known);
            });
        return (known.isOvertaken &&
                (isOfOneSession || !isAnnounced([&](const SAPAnnouncement& other) {
                     return !other.isOvertaken && isOneForReceivers(other, known);
                 }))) ||
               (known.isReplaced && !isAnnounced([&](const SAPAnnouncement& other) {
                    return !other.isReplaced && isOneEntry(other, known);
                }));
    }

    std::vector<SAPAnnouncement> sessions_;
};

} // namespace AES67
