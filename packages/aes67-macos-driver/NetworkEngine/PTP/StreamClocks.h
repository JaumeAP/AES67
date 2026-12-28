//
// StreamClocks.h
// AES67 macOS Driver
// Which PTP clocks the streams keep running, and whether one of them lets a
// stream carry audio yet.
//
#pragma once

#include "NetworkEngine/PTP/PTPDiagnostics.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <utility>

namespace AES67 {

/// The PTP clocks of this host, one for each domain. The streams reach them
/// through this and in no other way. The last three have an answer for a host
/// that has nothing to say.
struct DomainClocks {
    std::function<void(int)> start;
    std::function<void(int)> stop;
    std::function<bool(int)> isLocked;

    std::function<void(bool)> setEnabled{[](bool) {}};
    std::function<PTPDiagnostics(int)> diagnostics{[](int) { return PTPDiagnostics{}; }};
    /// The time of a locked clock, in nanoseconds. Asked by the threads that
    /// send: it may not block.
    std::function<std::optional<uint64_t>(int)> lockedTime{[](int) { return std::nullopt; }};
};

/// The rules, with no clock, socket or thread of its own. The two settings can
/// be changed and the questions asked from any thread; need() and stopAll() are
/// for one at a time.
class StreamClocks {
public:
    explicit StreamClocks(DomainClocks clocks) : clocks_(std::move(clocks)) {}

    /// Disabled, need() starts none. Those that run go with stopAll().
    void setEnabled(bool enabled) {
        enabled_.store(enabled, std::memory_order_relaxed);
        clocks_.setEnabled(enabled);
    }
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

    void setRequireLock(bool require) { requireLock_.store(require, std::memory_order_relaxed); }
    bool requiresLock() const { return requireLock_.load(std::memory_order_relaxed); }

    /// Whether a stream of this domain may begin to carry audio. Domain -1 is a
    /// stream without PTP, which has no lock to wait for.
    bool admits(int domain) const {
        return !requiresLock() || !enabled() || domain < 0 || clocks_.isLocked(domain);
    }

    PTPDiagnostics diagnostics(int domain) const { return clocks_.diagnostics(domain); }

    /// What a sender of this domain asks for the time.
    std::function<std::optional<uint64_t>()> referenceFor(int domain) const {
        return [lockedTime = clocks_.lockedTime, domain] { return lockedTime(domain); };
    }

    /// Starts the clocks of these domains that do not run yet, one for all the
    /// streams of a domain. One that runs is not stopped for want of a stream:
    /// other devices may follow it.
    void need(const std::set<int>& domains) {
        if (!enabled()) return;
        for (const int domain : domains) {
            if (domain < 0 || running_.count(domain) != 0) continue;
            clocks_.start(domain);
            running_.insert(domain);
        }
    }

    void stopAll() {
        for (const int domain : running_) clocks_.stop(domain);
        running_.clear();
    }

private:
    DomainClocks clocks_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> requireLock_{false};
    std::set<int> running_;
};

} // namespace AES67
