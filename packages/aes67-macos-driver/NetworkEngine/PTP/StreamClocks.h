//
// StreamClocks.h
// AES67 macOS Driver
// Which PTP clocks the streams keep running, and whether one of them lets a
// stream carry audio yet.
//
#pragma once

#include <atomic>
#include <functional>
#include <set>
#include <utility>

namespace AES67 {

/// The PTP clocks of this host, one for each domain.
struct DomainClocks {
    std::function<void(int)> start;
    std::function<void(int)> stop;
    std::function<bool(int)> isLocked;
};

/// The rules, with no clock, socket or thread of its own. The two settings can
/// be changed and admits() asked from any thread; need() is for one at a time.
class StreamClocks {
public:
    explicit StreamClocks(DomainClocks clocks) : clocks_(std::move(clocks)) {}

    void setEnabled(bool enabled) { enabled_.store(enabled, std::memory_order_relaxed); }
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

    void setRequireLock(bool require) { requireLock_.store(require, std::memory_order_relaxed); }
    bool requiresLock() const { return requireLock_.load(std::memory_order_relaxed); }

    /// Whether a stream of this domain may begin to carry audio. Domain -1 is a
    /// stream without PTP, which has no lock to wait for.
    bool admits(int domain) const {
        return !requiresLock() || !enabled() || domain < 0 || clocks_.isLocked(domain);
    }

    /// Runs the clocks of these domains, and stops the others it started,
    /// unless `keepOthers`. One clock serves all the streams of its domain.
    void need(const std::set<int>& domains, bool keepOthers = false) {
        std::set<int> needed;
        if (enabled()) needed.insert(domains.lower_bound(0), domains.end());

        for (const int domain : needed) {
            if (running_.count(domain) != 0) continue;
            clocks_.start(domain);
            running_.insert(domain);
        }
        if (keepOthers) return;
        for (auto it = running_.begin(); it != running_.end();) {
            if (needed.count(*it) != 0) {
                ++it;
                continue;
            }
            clocks_.stop(*it);
            it = running_.erase(it);
        }
    }

private:
    DomainClocks clocks_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> requireLock_{false};
    std::set<int> running_;
};

} // namespace AES67
