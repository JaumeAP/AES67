//
// StreamClocks.h
// AES67 macOS Driver
// Which PTP clocks the streams keep running, and whether one of them lets a
// stream carry audio yet.
//
#pragma once

#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "Profiles/CompatibilityProfile.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>

namespace AES67 {

/// The PTP clocks of a host, one for each domain. The streams reach them
/// through this and in no other way.
class DomainClocks {
public:
    virtual ~DomainClocks() = default;

    /// Starts the clock of a domain with the PTP role of the profile in use.
    virtual void start(int domain, PTPRoleConstraint role) = 0;
    virtual void stop(int domain) = 0;
    /// Also whether the clock has locked.
    virtual PTPDiagnostics diagnostics(int domain) const = 0;

    virtual void setEnabled(bool) {}
    /// The time of a locked clock, in nanoseconds. Asked by the threads that
    /// send: it may not block.
    virtual std::optional<uint64_t> lockedTime(int) const { return std::nullopt; }
};

/// The rules, with no clock, socket or thread of its own. The questions can be
/// asked from any thread and setRequireLock() called from any; setEnabled(),
/// need() and stopAll() are for one at a time.
class StreamClocks {
public:
    /// `clocks` outlives this, and whoever has a referenceFor() of it.
    explicit StreamClocks(DomainClocks& clocks) : clocks_(clocks) {}

    /// Disabled, none runs, and need() starts none.
    void setEnabled(bool enabled) {
        enabled_.store(enabled, std::memory_order_relaxed);
        clocks_.setEnabled(enabled);
        if (!enabled) stopAll();
    }
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

    void setRequireLock(bool require) { requireLock_.store(require, std::memory_order_relaxed); }
    bool requiresLock() const { return requireLock_.load(std::memory_order_relaxed); }

    /// Whether a stream of this domain may begin to carry audio. Domain -1 is a
    /// stream without PTP, which has no lock to wait for.
    bool admits(int domain) const {
        return !requiresLock() || !enabled() || domain < 0 || clocks_.diagnostics(domain).isLocked;
    }

    PTPDiagnostics diagnostics(int domain) const { return clocks_.diagnostics(domain); }

    /// What a sender of this domain asks for the time.
    std::function<std::optional<uint64_t>()> referenceFor(int domain) const {
        return [&clocks = clocks_, domain] { return clocks.lockedTime(domain); };
    }

    /// Starts the clocks of these domains that do not run yet, one for all the
    /// streams of a domain. One that runs is not stopped for want of a stream:
    /// other devices may follow it.
    void need(const std::set<int>& domains, PTPRoleConstraint role) {
        if (!enabled()) return;
        for (const int domain : domains) {
            if (domain < 0 || running_.count(domain) != 0) continue;
            clocks_.start(domain, role);
            running_.insert(domain);
        }
    }

    void stopAll() {
        for (const int domain : running_) clocks_.stop(domain);
        running_.clear();
    }

private:
    DomainClocks& clocks_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> requireLock_{false};
    std::set<int> running_;
};

} // namespace AES67
