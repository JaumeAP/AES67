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

    /// Starts the clocks of these domains that do not run yet, one for all the
    /// streams of a domain. One that runs is not stopped for want of a stream:
    /// other devices may follow it. Disabled, stops all of them.
    void need(const std::set<int>& domains) {
        if (!enabled()) {
            for (const int domain : running_) clocks_.stop(domain);
            running_.clear();
            return;
        }
        for (const int domain : domains) {
            if (domain < 0 || running_.count(domain) != 0) continue;
            clocks_.start(domain);
            running_.insert(domain);
        }
    }

private:
    DomainClocks clocks_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> requireLock_{false};
    std::set<int> running_;
};

} // namespace AES67
