//
// SAPSessionList.h
// AES67 macOS Driver
//
// The sessions a SAPListener has heard of, apart from its socket and thread so
// that it can be tested without them.
//
#pragma once

#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/Discovery/SAPSessionTimeout.h"
#include "NetworkEngine/Discovery/SessionDirectory.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>
#include <tuple>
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
    /// announced under two hashes (RFC 2974 sec 3), and its first description
    /// is listed still: that one was overtaken, and stays so when the second is
    /// withdrawn or expires.
    ///
    /// Every case is in the table of TestSAPSessionList.cpp.
    bool take(const SAPAnnouncement& heard) {
        // Here too and not only on reading: the driver never reads the list.
        dropExpired(heard.lastSeen);

        const auto existing =
            std::find_if(sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& known) {
                return SAPListener::sameSession(known, heard);
            });

        if (existing != sessions_.end()) {
            const bool isNews = existing->sessionDescription != heard.sessionDescription ||
                                isBackAgain(*existing);
            const bool isOvertaken = !isNews && existing->isOvertaken;
            const bool isReplaced = !isNews && existing->isReplaced;
            if (isNews) overtakeOthers(heard);
            // Refreshing lastSeen is what keeps a session from expiring.
            *existing = heard;
            existing->isRepeat = true;  // in the list: heard more than once
            existing->isOvertaken = isOvertaken;
            existing->isReplaced = isReplaced;
            return isNews;
        }
        overtakeOthers(heard);
        if (sessions_.size() >= kMost) {
            // One heard only once, and of those the LEAST-recently-seen, not
            // the earliest-inserted: a live session that keeps refreshing must
            // never be evicted ahead of a stale one. Chosen before the new one
            // is there, or among sessions that all repeat it would be the one
            // to go, every time.
            sessions_.erase(std::min_element(
                sessions_.begin(), sessions_.end(),
                [](const SAPAnnouncement& a, const SAPAnnouncement& b) {
                    return std::tie(a.isRepeat, a.lastSeen) < std::tie(b.isRepeat, b.lastSeen);
                }));
        }
        sessions_.push_back(heard);
        return true;
    }

    /// An explicit goodbye: what it names is gone now, and not after its
    /// timeout. So are the versions before that one, which are listed still
    /// when their sender changed them without withdrawing them: with only the
    /// newest gone, whoever reads this list would go back to an older one.
    ///
    /// Gives what ended with that, as it was announced and marked as a
    /// deletion, for whoever keeps a list by SessionDirectory::identityOf():
    /// one for each entry, the last that was said of it, and none while its
    /// host still says something of it.
    std::vector<SAPAnnouncement> withdraw(const SAPAnnouncement& deletion) {
        dropExpired(deletion.lastSeen);
        SessionOrigin last;  // of what it names, the newest
        for (const SAPAnnouncement& known : sessions_) {
            if (isNamedBy(known, deletion) &&
                (last.isEmpty() || known.origin.version > last.version)) {
                last = known.origin;
            }
        }
        const auto gone = std::stable_partition(
            sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& known) {
                const bool isBefore = known.sourceAddress == deletion.sourceAddress &&
                                      known.origin.hasSessionId() && known.origin == last &&
                                      known.origin.version < last.version;
                return !isBefore && !isNamedBy(known, deletion);
            });
        std::vector<SAPAnnouncement> withdrawn(gone, sessions_.end());
        sessions_.erase(gone, sessions_.end());

        std::stable_partition(withdrawn.begin(), withdrawn.end(),
                              [](const SAPAnnouncement& one) { return !one.isReplaced; });
        std::vector<SAPAnnouncement> ended;
        for (SAPAnnouncement& one : withdrawn) {
            const auto isSameEntry = [&](const SAPAnnouncement& other) {
                return isOneEntry(other, one);
            };
            const bool isStillSaid = std::any_of(
                sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& known) {
                    return !known.isReplaced && isSameEntry(known);
                });
            if (isStillSaid || std::any_of(ended.begin(), ended.end(), isSameEntry)) continue;
            one.isDeletion = true;
            one.isRepeat = false;
            ended.push_back(std::move(one));
        }
        return ended;
    }

    /// What is still announced. Swept here as well as in take(), so that a
    /// caller is never handed a session that has already timed out, also when
    /// nothing has been heard since.
    const std::vector<SAPAnnouncement>& current(std::chrono::steady_clock::time_point now) {
        dropExpired(now);
        return sessions_;
    }

private:
    void dropExpired(std::chrono::steady_clock::time_point now) {
        SAPSessionTimeout timeout;
        for (const SAPAnnouncement& session : sessions_) timeout.add(session.sessionDescription);
        sessions_.erase(std::remove_if(sessions_.begin(), sessions_.end(),
                                       [&](const SAPAnnouncement& session) {
                                           return now - session.lastSeen > timeout.value();
                                       }),
                        sessions_.end());
    }

    /// Whether the deletion names this one. By the hash when both have one: it
    /// names one version (RFC 2974 sec 3), and one that is not listed is an
    /// older one, or the second copy of a deletion that went out on two groups.
    /// Otherwise by the `o=` line that a deletion carries (sec 6), which names
    /// its own version and those before it, and nothing with an id of 0.
    static bool isNamedBy(const SAPAnnouncement& known, const SAPAnnouncement& deletion) {
        if (known.msgIdHash != 0 && deletion.msgIdHash != 0) {
            return SAPListener::sameSession(known, deletion);
        }
        return known.sourceAddress == deletion.sourceAddress && known.origin.hasSessionId() &&
               known.origin == deletion.origin && known.origin.version <= deletion.origin.version;
    }

    /// Whether the two, of one host, are one entry of the directory.
    static bool isOneEntry(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        const auto identityOf = [](const SAPAnnouncement& one) {
            return SessionDirectory::identityOf(one.origin, one.multicastAddress, one.port);
        };
        return a.sourceAddress == b.sourceAddress && identityOf(a) == identityOf(b);
    }

    /// Whether the two are two descriptions of one host with one `o=` line, or
    /// both without one.
    static bool haveOneOrigin(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return a.sourceAddress == b.sourceAddress && a.origin == b.origin &&
               a.sessionDescription != b.sessionDescription;
    }

    /// Whether the two are one session. A session id of 0 names none, and there
    /// the name has to be the same too: "Mic 2" says nothing about "Mic 1".
    static bool isOtherVersion(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return haveOneOrigin(a, b) &&
               (a.origin.hasSessionId() || a.sessionName == b.sessionName);
    }

    /// Whether the two are two descriptions of one entry of the directory.
    /// Without a session id that is for being at one address and port, whatever
    /// their names.
    static bool haveOneEntry(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return isOneEntry(a, b) && a.sessionDescription != b.sessionDescription;
    }

    /// `heard` is news, so what else its host said of that session, or of that
    /// entry of the directory, is not what it says now.
    void overtakeOthers(const SAPAnnouncement& heard) {
        for (SAPAnnouncement& known : sessions_) {
            if (isOtherVersion(known, heard)) known.isOvertaken = true;
            if (haveOneEntry(known, heard)) known.isReplaced = true;
        }
    }

    /// Whether the host, announcing this one again, has gone back to it. With a
    /// session id of 0 the one that came after may be a second session: while
    /// that one is listed, the two are taken for two that are both there, or
    /// they would each be news in turns. Once it is gone, the first of the
    /// others to be heard has its place.
    bool isBackAgain(const SAPAnnouncement& known) const {
        const auto isOver = [&](auto isThatOne) {
            return std::none_of(sessions_.begin(), sessions_.end(), isThatOne);
        };
        return (known.isOvertaken &&
                (known.origin.hasSessionId() || isOver([&](const SAPAnnouncement& other) {
                     return isOtherVersion(other, known) && !other.isOvertaken;
                 }))) ||
               (known.isReplaced && isOver([&](const SAPAnnouncement& other) {
                    return haveOneEntry(other, known) && !other.isReplaced;
                }));
    }

    std::vector<SAPAnnouncement> sessions_;
};

} // namespace AES67
