//
// StreamClocks.h
// AES67 macOS Driver
// Which PTP clocks the streams keep running, and whether one of them lets a
// stream carry audio yet.
//
#pragma once

#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "Profiles/CompatibilityProfile.h"
#include "NetworkEngine/PTP/RefclkIdentity.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>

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

/// The grandmaster that the senders of a domain are timed by.
struct FollowedGrandmaster {
    std::string identity;   ///< as a=ts-refclk writes it, or empty for none
    /// When that last changed, in seconds since 1970; when it never did, the
    /// time this run first asked. Always more than the time before. The date and
    /// not a count, which would begin again with the driver: a session's version
    /// may not go back.
    uint64_t since{0};
};

/// The host's clock, in seconds since 1970: the default time of a grandmaster's change.
inline uint64_t systemSeconds() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

/// The rules, with no PTP clock, socket or thread of its own. The questions can be
/// asked from any thread and setRequireLock() called from any; setEnabled(),
/// need() and stopAll() are for one at a time.
class StreamClocks {
public:
    /// `clocks` outlives this, and whoever has a referenceFor() of it.
    /// `wallSeconds` is the time a grandmaster's change is dated by, in seconds
    /// since 1970; the host's clock unless a test gives its own.
    explicit StreamClocks(DomainClocks& clocks,
                          std::function<uint64_t()> wallSeconds = systemSeconds)
        : clocks_(clocks), wallSeconds_(std::move(wallSeconds)) {}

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

    /// Brings the grandmaster of a domain up to date with its clock. Called
    /// before followed() by whoever lists the senders. A domain asked for the
    /// first time starts at this run's time, so a version announced after a
    /// restart is above the one before it.
    void refresh(int domain) {
        if (domain < 0) return;
        const bool on = enabled();
        const PTPDiagnostics now = on ? clocks_.diagnostics(domain) : PTPDiagnostics{};
        const std::lock_guard<std::mutex> lock(followedMutex_);
        const auto [entry, fresh] = followed_.try_emplace(domain);
        FollowedGrandmaster& known = entry->second;
        if (fresh) known.since = wallSeconds_();
        // Read again under the lock: setEnabled(false) stops the clocks and
        // clears the identity under the same lock, so this either sees the
        // stop or runs before it.
        if (!on || !enabled()) return;
        if (now.role == PTPDiagnostics::Role::Master) {
            change(known, {});
        } else if (now.isLocked && !now.masterClockID.empty()) {
            change(known, asRefclkIdentity(now.masterClockID));
        }
    }

    /// The grandmaster of the lock there is, as refresh() last found it. When
    /// the lock is lost it stays the one last followed, since the timestamps
    /// still count by it. None while this host is the grandmaster itself: it
    /// follows nobody then. A domain never refreshed has no date yet.
    FollowedGrandmaster followed(int domain) const {
        if (domain < 0) return {};
        const std::lock_guard<std::mutex> lock(followedMutex_);
        const auto found = followed_.find(domain);
        const FollowedGrandmaster known = found == followed_.end() ? FollowedGrandmaster{} : found->second;
        if (!enabled()) {
            // Nothing is followed while PTP is off, but the date of the last
            // change still counts: a version announced with it may not go back.
            FollowedGrandmaster quiet;
            quiet.since = known.since;
            return quiet;
        }
        return known;
    }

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
        const std::lock_guard<std::mutex> lock(followedMutex_);
        for (auto& [domain, known] : followed_) change(known, {});
    }

private:
    void change(FollowedGrandmaster& known, const std::string& identity) const {
        if (known.identity == identity) return;
        known.identity = identity;
        known.since = std::max(wallSeconds_(), known.since + 1);
    }

    DomainClocks& clocks_;
    std::function<uint64_t()> wallSeconds_;
    std::atomic<bool> enabled_{false};
    std::atomic<bool> requireLock_{false};
    std::set<int> running_;
    mutable std::mutex followedMutex_;
    std::map<int, FollowedGrandmaster> followed_;
};

} // namespace AES67
