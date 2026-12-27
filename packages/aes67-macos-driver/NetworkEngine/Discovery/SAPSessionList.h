//
// SAPSessionList.h
// AES67 macOS Driver
//
// The sessions a SAPListener has heard of, apart from its socket and thread so
// that it can be tested without them.
//
#pragma once

#include "NetworkEngine/Discovery/SAPListener.h"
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
    /// (RFC 2974 sec 3), and its first description is listed still.
    bool take(const SAPAnnouncement& heard) {
        // Here too and not only on reading: the driver never reads the list.
        dropExpired(heard.lastSeen);

        const auto existing =
            std::find_if(sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& known) {
                return SAPListener::sameSession(known, heard);
            });

        if (heard.isDeletion) {
            // An explicit goodbye: gone now, and not after kSessionTimeout.
            if (existing != sessions_.end()) sessions_.erase(existing);
            return false;
        }
        if (existing != sessions_.end()) {
            const bool isRepeat = existing->sessionDescription == heard.sessionDescription &&
                                  !saidOtherwiseSince(*existing);
            // Refreshing lastSeen is what keeps a session from expiring.
            *existing = heard;
            existing->isRepeat = true;  // in the list: heard more than once
            return !isRepeat;
        }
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

    /// What is still announced. Swept here as well as in take(), so that a
    /// caller is never handed a session that has already timed out, also when
    /// nothing has been heard since.
    const std::vector<SAPAnnouncement>& current(std::chrono::steady_clock::time_point now) {
        dropExpired(now);
        return sessions_;
    }

private:
    void dropExpired(std::chrono::steady_clock::time_point now) {
        sessions_.erase(std::remove_if(sessions_.begin(), sessions_.end(),
                                       [&](const SAPAnnouncement& session) {
                                           return now - session.lastSeen >
                                                  SAPListener::kSessionTimeout;
                                       }),
                        sessions_.end());
    }

    /// Whether the host has announced the same session, by its `o=` line, with
    /// another description after this one. Not for a session id of 0, which is
    /// what a sender that never chose one writes for all it has (see
    /// sameOrigin() in SinkFollow.h): its sessions would each be news in turns.
    bool saidOtherwiseSince(const SAPAnnouncement& known) const {
        return hasSessionId(known.originIdentity) &&
               std::any_of(sessions_.begin(), sessions_.end(), [&](const SAPAnnouncement& other) {
                   return other.lastSeen > known.lastSeen &&
                          other.sourceAddress == known.sourceAddress &&
                          other.originIdentity == known.originIdentity &&
                          other.sessionDescription != known.sessionDescription;
               });
    }

    /// Of SessionDirectory::originIdentity(), "o:<user> <sess-id> <address>".
    static bool hasSessionId(const std::string& identity) {
        const size_t id = identity.find(' ');
        return id != std::string::npos &&
               identity.find_first_not_of('0', id + 1) != identity.find(' ', id + 1);
    }

    std::vector<SAPAnnouncement> sessions_;
};

} // namespace AES67
