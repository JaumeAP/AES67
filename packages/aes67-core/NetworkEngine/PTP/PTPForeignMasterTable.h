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
// Socket-free and time-injected, like PTPPeerTable, and not synchronised: the
// port that owns one guards it.
//
#pragma once

#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <vector>

namespace AES67 {

class PTPForeignMasterTable {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    /// sec 9.3.2.4.5 asks for at least five. Bounded because the identities
    /// come off the wire, where anybody can invent as many as they like.
    static constexpr size_t kMaxForeignMasters = 16;

    /// Takes the newest Announce of a port, better or worse than its last
    /// one. It counts until `receiptTimeout` after its lastReceived.
    void record(const PTPAnnounceData& announce, std::chrono::nanoseconds receiptTimeout) {
        const TimePoint now = announce.lastReceived;
        records_.erase(std::remove_if(records_.begin(), records_.end(),
                                      [&](const Record& r) {
                                          return !r.isLive(now) ||
                                                 sameSource(r.announce.dataset, announce.dataset);
                                      }),
                       records_.end());
        records_.push_back({announce, receiptTimeout});
        if (records_.size() > kMaxForeignMasters) evictOne(now);
    }

    /// The best master alive at `now`, if any. The best path to each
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
        std::chrono::nanoseconds receiptTimeout;

        bool isLive(TimePoint now) const {
            return now - announce.lastReceived <= receiptTimeout;
        }
    };

    const Record* findBest(TimePoint now) const {
        const Record* found = nullptr;
        for (const Record& r : records_) {
            if (!r.isLive(now) || hasBetterPath(r, now)) continue;
            if (found == nullptr || isBetterMaster(r.announce.dataset, found->announce.dataset)) {
                found = &r;
            }
        }
        return found;
    }

    bool hasBetterPath(const Record& r, TimePoint now) const {
        return std::any_of(records_.begin(), records_.end(), [&](const Record& other) {
            return other.isLive(now) &&
                   sameGrandmaster(other.announce.dataset, r.announce.dataset) &&
                   isBetterPath(other.announce.dataset, r.announce.dataset);
        });
    }

    /// The one unheard for longest, but never the best: a flood of invented
    /// identities must not push out the master in use.
    void evictOne(TimePoint now) {
        const Record* keep = findBest(now);
        auto oldest = records_.end();
        for (auto it = records_.begin(); it != records_.end(); ++it) {
            if (&*it == keep) continue;
            if (oldest == records_.end() ||
                it->announce.lastReceived < oldest->announce.lastReceived) {
                oldest = it;
            }
        }
        records_.erase(oldest);
    }

    std::vector<Record> records_;
};

}  // namespace AES67
