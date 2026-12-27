//
// PTPForeignMasterTable.h
// AES67 core
// The masters heard on a segment, and which of them is the best alive.
//
// One record per foreign port, holding its most recent Announce (IEEE
// 1588-2008 sec 9.3.2), each with its own receipt timeout (sec 9.2.6.11). One
// remembered master is not enough: when it leaves, the next best has been
// announcing all along and has to be known already.
//
// One Announce is not a master (sec 9.3.2.5). It takes a second within four of
// the sender's intervals, so a stray or forged message can neither become the
// parent nor silence the one there is.
//
// Socket-free and time-injected, like PTPPeerTable, and not synchronised: the
// port that owns one guards it.
//
#pragma once

#include "NetworkEngine/PTP/PTPIntervals.h"
#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

namespace AES67 {

/// The interval to time a master by: the one it announces itself (IEEE
/// 1588-2008 sec 9.2.6.11), or `fallback` when that is outside the bounds a
/// port should obey. Timed by the listener's own, a master that announces less
/// often would be given up between two of its messages.
inline std::chrono::nanoseconds announceIntervalOf(int8_t logAdvertised, int8_t minLog,
                                                   int8_t maxLog,
                                                   std::chrono::nanoseconds fallback) {
    const bool usable = logAdvertised >= minLog && logAdvertised <= maxLog;
    return usable ? logIntervalToNs(logAdvertised) : fallback;
}

class PTPForeignMasterTable {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    /// sec 9.3.2.4.5 asks for at least five. Bounded because the identities
    /// come off the wire, where anybody can invent as many as they like.
    static constexpr size_t kMaxForeignMasters = 16;

    /// FOREIGN_MASTER_TIME_WINDOW, in announce intervals (sec 9.3.2.4.4).
    static constexpr int kTimeWindowIntervals = 4;

    /// Takes the newest Announce of a port, better or worse than its last
    /// one. `interval` is how often that port announces, and it may stay
    /// silent for `receiptTimeoutMultiplier` of them.
    void record(const PTPAnnounceData& announce, std::chrono::nanoseconds interval,
                int receiptTimeoutMultiplier) {
        const TimePoint now = announce.lastReceived;
        Record newest{announce, interval, interval * receiptTimeoutMultiplier, false};

        const auto previous =
            std::find_if(records_.begin(), records_.end(), [&](const Record& r) {
                return sameSource(r.announce.dataset, announce.dataset);
            });
        if (previous != records_.end()) newest.qualified = qualifies(*previous, newest);

        records_.erase(std::remove_if(records_.begin(), records_.end(),
                                      [&](const Record& r) {
                                          return r.isForgotten(now) ||
                                                 sameSource(r.announce.dataset, announce.dataset);
                                      }),
                       records_.end());
        if (records_.size() >= kMaxForeignMasters) evictOne(now);
        records_.push_back(newest);
    }

    /// The best qualified master alive at `now`, if any. The best path to each
    /// grandmaster first and the best grandmaster among those after: a path
    /// that still relays what a grandmaster used to be must not be compared
    /// with the other grandmasters, or three records can each beat the next.
    std::optional<PTPAnnounceData> best(TimePoint now) const {
        const Record* found = findBest(now);
        if (found == nullptr) return std::nullopt;
        return found->announce;
    }

    size_t size() const { return records_.size(); }
    void clear() { records_.clear(); }

private:
    struct Record {
        PTPAnnounceData announce;
        std::chrono::nanoseconds interval;
        std::chrono::nanoseconds receiptTimeout;
        bool qualified;

        bool isLive(TimePoint now) const {
            return now - announce.lastReceived <= receiptTimeout;
        }

        /// May be chosen. A path of 255 steps or more never is (sec 9.3.2.5).
        bool isCandidate(TimePoint now) const {
            return qualified && isLive(now) && announce.dataset.stepsRemoved < MAX_STEPS_REMOVED;
        }

        /// Of no more use, not even for qualifying the next Announce.
        bool isForgotten(TimePoint now) const {
            return !isLive(now) && now - announce.lastReceived > interval * kTimeWindowIntervals;
        }
    };

    /// Whether `newest` makes its port a master: the port was one already and
    /// has not timed out, or this is the second Announce within the window. The
    /// longer of the two intervals sets the window, because a port that has
    /// just changed its interval is no less regular for it.
    static bool qualifies(const Record& previous, const Record& newest) {
        const TimePoint now = newest.announce.lastReceived;
        if (previous.qualified && previous.isLive(now)) return true;
        return now - previous.announce.lastReceived <=
               std::max(previous.interval, newest.interval) * kTimeWindowIntervals;
    }

    const Record* findBest(TimePoint now) const {
        const Record* found = nullptr;
        for (const Record& r : records_) {
            if (!r.isCandidate(now) || hasBetterPath(r, now)) continue;
            if (found == nullptr || isBetterMaster(r.announce.dataset, found->announce.dataset)) {
                found = &r;
            }
        }
        return found;
    }

    bool hasBetterPath(const Record& r, TimePoint now) const {
        return std::any_of(records_.begin(), records_.end(), [&](const Record& other) {
            return other.isCandidate(now) &&
                   sameGrandmaster(other.announce.dataset, r.announce.dataset) &&
                   isBetterPath(other.announce.dataset, r.announce.dataset);
        });
    }

    /// Makes room for a newcomer. The unqualified go first and then the one
    /// unheard for longest, never the best: a flood of invented identities
    /// must push out neither the master in use nor the one waiting behind it.
    void evictOne(TimePoint now) {
        const Record* keep = findBest(now);
        auto victim = records_.end();
        for (auto it = records_.begin(); it != records_.end(); ++it) {
            if (&*it == keep) continue;
            if (victim == records_.end() || goesBefore(*it, *victim)) victim = it;
        }
        records_.erase(victim);
    }

    static bool goesBefore(const Record& a, const Record& b) {
        if (a.qualified != b.qualified) return !a.qualified;
        return a.announce.lastReceived < b.announce.lastReceived;
    }

    std::vector<Record> records_;
};

}  // namespace AES67
