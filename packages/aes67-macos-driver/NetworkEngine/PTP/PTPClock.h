//
// PTPClock.h
// AES67 macOS Driver - Build #9
// PTP (IEEE 1588-2008) clock implementation with multi-domain support
//

#pragma once

#include "Shared/Types.h"
#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include <thread>
#include <atomic>
#include "NetworkEngine/PTP/PTPMasterSettings.h"
#include "Profiles/CompatibilityProfile.h"
#include <memory>
#include <map>
#include <mutex>
#include <optional>

// Forward declarations (in AES67 namespace, defined later)

namespace AES67 {

/// The settings with masterCapable set by the PTP role the active compatibility
/// profile fixes: true for ForcedMaster, false for ForcedSlave, the file's
/// value for Any.
PTPMasterSettings withPTPRoleConstraint(PTPMasterSettings settings, PTPRoleConstraint role);

// Forward declarations
struct SDPSession;
class PTPDInterface;

//
// Local Clock (fallback when PTP not available)
//
class LocalClock {
public:
    LocalClock();

    // Get current time in nanoseconds
    uint64_t getTime() const;

    // Get time in microseconds
    uint64_t getTimeMicroseconds() const;
};

//
// PTP Clock
//
// Single PTP domain clock instance
// Runs ptpd daemon and synchronizes to network master
//
class PTPClock {
public:
    /// A clock that finds the network interface itself. The role is the PTP
    /// role of the active profile; it sets master capability over the file.
    PTPClock(int domain, PTPRoleConstraint role);
    /// A clock over an interface that is set up already, with no network
    /// interface to look for.
    PTPClock(int domain, std::unique_ptr<PTPDInterface> ptpdInterface);
    ~PTPClock();

    // Prevent copy/move
    PTPClock(const PTPClock&) = delete;
    PTPClock& operator=(const PTPClock&) = delete;

    //
    // Control
    //

    bool start();
    void stop();
    bool isRunning() const { return running_.load(); }

    //
    // Time Access
    //

    // Get current PTP time (nanoseconds), or the local clock's while
    // getLockedTime() has none
    uint64_t getTime() const;

    /// PTP time in nanoseconds, or nothing while not locked, or while it is in
    /// doubt whether one of the clocks was set: what is counted on from it is
    /// to go on counting. The lock and the offset are one answer here:
    /// isLocked() and then getTime() can give the local time for a clock that
    /// was locked when asked.
    std::optional<uint64_t> getLockedTime() const;

    // Get PTP time in microseconds
    uint64_t getTimeMicroseconds() const;

    //
    // Status
    //

    bool isLocked() const;
    int64_t getOffsetNs() const;
    int getDomain() const { return domain_; }

    // Get master clock ID
    std::string getMasterClockID() const;

    /// Full diagnostic snapshot — role, competitor, message counts, not just
    /// the individual fields the getters above expose. What
    /// AES67Device's custom property (Shared/CustomProperties.h) actually
    /// serves to ManagerApp.
    PTPDiagnostics getDiagnostics() const;

    // Get clock quality
    uint8_t getClockClass() const;
    uint8_t getClockAccuracy() const;

private:
    // PTP management thread - not needed anymore with PTPDInterface
    void ptpThread();

    int domain_;
    std::atomic<bool> running_{false};

    // PTPD Interface for actual PTP synchronization
    std::unique_ptr<PTPDInterface> ptpdInterface_;

    // Local clock for time calculation
    std::unique_ptr<LocalClock> localClock_;
};

//
// PTP Clock Manager
//
// Manages multiple PTP clocks (one per domain)
// Provides unified interface for time access
//
class PTPClockManager {
public:
    static PTPClockManager& getInstance();

    //
    // Control
    //

    // Enable/disable PTP globally
    void setPTPEnabled(bool enabled);
    bool isPTPEnabled() const { return globalEnabled_.load(); }

    //
    // Clock Management
    //

    // Get or create PTP clock for domain. The role is used only when the clock
    // is created; a clock that runs keeps the role it was started with.
    std::shared_ptr<PTPClock> getClockForDomain(int domain, PTPRoleConstraint role);

    // Remove clock for domain
    void removeClock(int domain);

    // Get all active domains
    std::vector<int> getActiveDomains() const;

    //
    // Time Access
    //

    // Get time for specific stream (uses stream's PTP domain or fallback)
    uint64_t getTimeForStream(const SDPSession& sdp);

    // Get time for specific domain (or fallback if not available)
    uint64_t getTimeForDomain(int domain);

    /// PTP time of a domain, or nothing: PTP off, no clock for the domain, or
    /// one that is not locked or is in doubt. Never blocks, so an audio thread
    /// may ask; while another thread holds the list of clocks the answer is
    /// nothing as well.
    std::optional<uint64_t> getLockedTimeForDomain(int domain) const;

    // Get fallback local time
    uint64_t getLocalTime() const;

    /// Full diagnostic snapshot for a domain, or a default (disconnected,
    /// slave) PTPDiagnostics{} if that domain has no clock instance.
    PTPDiagnostics getDiagnostics(int domain);

private:
    PTPClockManager();
    ~PTPClockManager() = default;

    // Prevent copy/move
    PTPClockManager(const PTPClockManager&) = delete;
    PTPClockManager& operator=(const PTPClockManager&) = delete;

    // Clock instances
    std::map<int, std::shared_ptr<PTPClock>> clocks_;
    mutable std::mutex clocksMutex_;

    // Global enable/disable
    std::atomic<bool> globalEnabled_{true};

    // Fallback clock
    std::unique_ptr<LocalClock> fallbackClock_;
};

} // namespace AES67
