//
// SAPSessionList.h
// AES67 macOS Driver
//
// The sessions a SAPListener has heard of, apart from its socket and thread so
// that it can be tested without them.
//
#pragma once

#include "NetworkEngine/Discovery/SAPListener.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <vector>

namespace AES67 {

class SAPSessionList {
public:
    /// Backstop against a flood of one-shot sessions, whoever they claim to
    /// come from. Expiry is the real mechanism.
    static constexpr size_t kMost = 50;

    /// Files an announcement or a deletion. Gives whether it is a session that
    /// was not listed: a repeat, which announcers send indefinitely, is not.
    bool take(const SAPAnnouncement& heard) {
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
            // Refreshing lastSeen is what keeps a session from expiring.
            *existing = heard;
            return false;
        }
        sessions_.push_back(heard);
        if (sessions_.size() > kMost) {
            // The LEAST-recently-seen entry, not the earliest-inserted: a live
            // session that keeps refreshing must never be evicted ahead of a
            // stale one.
            sessions_.erase(std::min_element(sessions_.begin(), sessions_.end(),
                                             [](const SAPAnnouncement& a, const SAPAnnouncement& b) {
                                                 return a.lastSeen < b.lastSeen;
                                             }));
        }
        return true;
    }

    /// What is still announced. Expired here rather than on a timer: this is
    /// the only place the list is read, so the sweep costs nothing extra and a
    /// caller can never be handed a session that has already timed out.
    const std::vector<SAPAnnouncement>& current(std::chrono::steady_clock::time_point now) {
        sessions_.erase(std::remove_if(sessions_.begin(), sessions_.end(),
                                       [&](const SAPAnnouncement& session) {
                                           return now - session.lastSeen >
                                                  SAPListener::kSessionTimeout;
                                       }),
                        sessions_.end());
        return sessions_;
    }

private:
    std::vector<SAPAnnouncement> sessions_;
};

} // namespace AES67
