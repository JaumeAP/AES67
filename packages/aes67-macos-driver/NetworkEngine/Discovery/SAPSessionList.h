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

    /// Files an announcement or a deletion. Gives whether it is news. A repeat,
    /// which announcers send indefinitely, is not: the description that is
    /// listed, whose time was not over, and the last one its host sent of that
    /// session. One that changes and changes back is announced under two hashes
    /// (RFC 2974 sec 3), and its first description is listed still: that one
    /// was overtaken, and stays so when the second is withdrawn or expires.
    ///
    /// Every case is in the table of TestSAPSessionList.cpp.
    bool take(const SAPAnnouncement& heard) {
        if (heard.isDeletion) {
            withdraw(heard);
            return false;
        }
        // Here too and not only on reading: the driver never reads the list.
        dropExpired(heard.lastSeen);

        const auto existing =
            std::find_if(sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& known) {
                return SAPListener::sameSession(known, heard);
            });

        if (existing != sessions_.end()) {
            const bool isNews = existing->sessionDescription != heard.sessionDescription ||
                                isBackAgain(*existing, heard.lastSeen);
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
    /// timeout. Gives what ended with that, as it was announced and marked as a
    /// deletion, for whoever keeps a list by SessionDirectory::identityOf(). An
    /// announcement that leaves while its host says something newer of the same
    /// session is not in it.
    std::vector<SAPAnnouncement> withdraw(const SAPAnnouncement& deletion) {
        dropExpired(deletion.lastSeen);
        const auto gone = std::stable_partition(
            sessions_.begin(), sessions_.end(),
            [&](const SAPAnnouncement& known) { return !isWithdrawnBy(known, deletion); });
        std::vector<SAPAnnouncement> withdrawn(gone, sessions_.end());
        sessions_.erase(gone, sessions_.end());

        withdrawn.erase(std::remove_if(withdrawn.begin(), withdrawn.end(),
                                       [&](const SAPAnnouncement& one) { return isStillSaid(one); }),
                        withdrawn.end());
        for (SAPAnnouncement& one : withdrawn) {
            one.isDeletion = true;
            one.isRepeat = false;
        }
        return withdrawn;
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

    /// Whether the deletion is about this one. By the hash when both have one: it
    /// names one version (RFC 2974 sec 3), and one that is not listed is an
    /// older one, or the second copy of a deletion that went out on two groups.
    /// Otherwise by the `o=` line that a deletion carries (sec 6), which names
    /// its own version and those before it, and nothing with an id of 0.
    static bool isWithdrawnBy(const SAPAnnouncement& known, const SAPAnnouncement& deletion) {
        if (known.msgIdHash != 0 && deletion.msgIdHash != 0) {
            return SAPListener::sameSession(known, deletion);
        }
        return known.sourceAddress == deletion.sourceAddress && known.origin.hasSessionId() &&
               known.origin == deletion.origin && known.origin.version <= deletion.origin.version;
    }

    /// Whether the host of one that has left the list still announces what is
    /// one entry of the directory with it. One that was overtaken, or replaced
    /// where the entry goes by the place, is not what the entry shows.
    bool isStillSaid(const SAPAnnouncement& left) const {
        const auto identityOf = [](const SAPAnnouncement& one) {
            return SessionDirectory::identityOf(one.sessionDescription, one.multicastAddress,
                                                one.port);
        };
        const std::string identity = identityOf(left);
        return std::any_of(sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& known) {
            return known.sourceAddress == left.sourceAddress &&
                   !(known.origin.hasSessionId() ? known.isOvertaken : known.isReplaced) &&
                   identityOf(known) == identity;
        });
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

    /// Whether the two are one entry of the directory for being at one address
    /// and port, whatever their names: see SessionDirectory::identityOf().
    static bool haveOneEntry(const SAPAnnouncement& a, const SAPAnnouncement& b) {
        return haveOneOrigin(a, b) && !a.origin.hasSessionId() &&
               a.multicastAddress == b.multicastAddress && a.port == b.port;
    }

    /// `heard` is news, so what else its host said of that session, or at that
    /// address and port, is not what it says now.
    void overtakeOthers(const SAPAnnouncement& heard) {
        for (SAPAnnouncement& known : sessions_) {
            if (isOtherVersion(known, heard)) known.isOvertaken = true;
            if (haveOneEntry(known, heard)) known.isReplaced = true;
        }
    }

    /// Whether the host, announcing this one again, has gone back to it. With a
    /// session id of 0 the one that came after may be a second session: while
    /// that one is announced, the two are taken for two that are both there, or
    /// they would each be news in turns. Once it is gone, or silent, the first
    /// of the others to be heard has its place. Silent is: not heard between
    /// the last two times this one was, so that two sessions announced at any
    /// one period never are, and not for kHostTimeout.
    bool isBackAgain(const SAPAnnouncement& known,
                     std::chrono::steady_clock::time_point now) const {
        const auto isOver = [&](auto isThatOne) {
            return std::none_of(sessions_.begin(), sessions_.end(),
                                [&](const SAPAnnouncement& other) {
                                    const bool isSilent =
                                        other.lastSeen < known.lastSeen &&
                                        now - other.lastSeen > SessionDirectory::kHostTimeout;
                                    return !isSilent && isThatOne(other);
                                });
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
