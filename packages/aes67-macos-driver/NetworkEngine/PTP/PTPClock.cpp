//
// PTPClock.cpp
// AES67 macOS Driver - Build #9
// Multi-domain PTP clock implementation with graceful fallback
//

#include <iterator>
#include <algorithm>
#include "PTPClock.h"
#include "AudioClockDeviceList.h"
#include "PTPDInterface.h"
#include "NetworkEngine/PTP/PTPMasterSettings.h"
#include "Driver/SDPParser.h"
#include <chrono>
#include <cstring>
#include <iostream>
#include <limits>

namespace AES67 {

//
// LocalClock Implementation
//

LocalClock::LocalClock() {
}

uint64_t LocalClock::getTime() const {
    auto now = std::chrono::system_clock::now();
    auto duration = now.time_since_epoch();
    auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(duration);
    return nanos.count();
}

uint64_t LocalClock::getTimeMicroseconds() const {
    auto now = std::chrono::system_clock::now();
    auto duration = now.time_since_epoch();
    auto micros = std::chrono::duration_cast<std::chrono::microseconds>(duration);
    return micros.count();
}

//
// PTPClock Implementation
//

PTPMasterSettings withPTPRoleConstraint(PTPMasterSettings settings, PTPRoleConstraint role) {
    switch (role) {
        case PTPRoleConstraint::ForcedMaster: settings.masterCapable = true; break;
        case PTPRoleConstraint::ForcedSlave: settings.masterCapable = false; break;
        case PTPRoleConstraint::Any: break;
    }
    return settings;
}

PTPClock::PTPClock(int domain, PTPRoleConstraint role)
    : domain_(domain)
    , running_(false)
    , localClock_(std::make_unique<LocalClock>())
{
    // Initialize the PTPD interface for this domain.
    // Pass useStub=false to enable real IEEE 1588 PTP synchronization.
    // While the sockets of ports 319 and 320 cannot be opened there is no lock,
    // and PTPDInterface goes on trying.
    ptpdInterface_ = std::make_unique<PTPDInterface>(/* useStub= */ false);
    ptpdInterface_->setDomain(domain);

    // Master capability is opt-in, driven by whatever ManagerApp's clock
    // source picker last saved — absent that file, masterCapable defaults
    // to false and this is a no-op: identical to the driver's behavior
    // before this feature existed.
    PTPMasterSettingsManager settingsManager;
    PTPMasterSettings masterSettings = withPTPRoleConstraint(settingsManager.load(), role);
    // What the installation set: priorities, rates, delay mechanism and
    // the DSCP. Read when the engines are built, just below.
    ptpdInterface_->setSettings(masterSettings);
    if (masterSettings.masterCapable) {
        PTPClockSourceKind kind = PTPClockSourceKind::Internal;
        AudioDeviceID lockToDevice = kAudioObjectUnknown;

        if (masterSettings.clockSourceKind == "localAudioDevice" &&
            !masterSettings.lockToDeviceUID.empty()) {
            lockToDevice = resolveAudioDeviceUID(masterSettings.lockToDeviceUID);
            if (lockToDevice == kAudioObjectUnknown) {
                std::cerr << "[PTPClock] Configured clock source device (UID "
                          << masterSettings.lockToDeviceUID
                          << ") not found — falling back to internal clock" << '\n';
            } else {
                kind = PTPClockSourceKind::LocalAudioDevice;
            }
        }

        ptpdInterface_->enableMasterCapability(kind, lockToDevice);
        std::cout << "[PTPClock] Master capability enabled, clock source kind="
                  << (kind == PTPClockSourceKind::Internal ? "internal" : "localAudioDevice")
                  << '\n';
    }

    // Empty: the PTP ports detect the interface at each start, so one that has
    // its address later is still found.
    if (!ptpdInterface_->init("")) {
        std::cerr << "[PTPClock] Failed to initialize PTPD interface for domain "
                  << domain << '\n';
        // Handle initialization failure
        ptpdInterface_.reset();
    }
}

PTPClock::PTPClock(int domain, std::unique_ptr<PTPDInterface> ptpdInterface)
    : domain_(domain)
    , ptpdInterface_(std::move(ptpdInterface))
    , localClock_(std::make_unique<LocalClock>())
{
}

PTPClock::~PTPClock() {
    stop();
}

bool PTPClock::start() {
    if (running_) {
        return false;
    }

    running_ = true;

    // Start the PTPD interface
    if (ptpdInterface_) {
        ptpdInterface_->start();
    }

    return true;
}

void PTPClock::stop() {
    if (!running_) {
        return;
    }

    running_ = false;

    // Stop the PTPD interface
    if (ptpdInterface_) {
        ptpdInterface_->stop();
    }
}

uint64_t PTPClock::getTime() const {
    return getLockedTime().value_or(localClock_->getTime());
}

std::optional<uint64_t> PTPClock::getLockedTime() const {
    if (!ptpdInterface_) return std::nullopt;
    const std::optional<int64_t> offset = ptpdInterface_->getState().offset.lockedOffsetNs();
    if (!offset) return std::nullopt;
    return localClock_->getTime() - static_cast<uint64_t>(*offset);
}

uint64_t PTPClock::getTimeMicroseconds() const {
    return getTime() / 1000;
}

std::string PTPClock::getMasterClockID() const {
    if (ptpdInterface_) {
        return ptpdInterface_->getDiagnostics().masterClockID;
    }
    return "";
}

uint8_t PTPClock::getClockClass() const {
    if (ptpdInterface_) {
        return static_cast<uint8_t>(ptpdInterface_->getState().clockClass.load());
    }
    return 248; // Default to slave-only clock
}

uint8_t PTPClock::getClockAccuracy() const {
    if (ptpdInterface_) {
        return static_cast<uint8_t>(ptpdInterface_->getState().clockAccuracy.load());
    }
    return 0xFE; // Unknown accuracy
}

bool PTPClock::isLocked() const {
    if (ptpdInterface_) {
        return ptpdInterface_->getState().offset.locked();
    }
    return false;
}

int64_t PTPClock::getOffsetNs() const {
    if (ptpdInterface_) {
        return ptpdInterface_->getState().offset.offsetNs();
    }
    return 0;
}

PTPDiagnostics PTPClock::getDiagnostics() const {
    if (ptpdInterface_) {
        return ptpdInterface_->getDiagnostics();
    }
    return PTPDiagnostics{};
}

void PTPClock::ptpThread() {
    // This method is no longer needed since PTPDInterface handles its own threading
}

//
// PTPClockManager Implementation
//

PTPClockManager::PTPClockManager()
    : fallbackClock_(std::make_unique<LocalClock>())
{
}

PTPClockManager& PTPClockManager::getInstance() {
    static PTPClockManager instance;
    return instance;
}

void PTPClockManager::setPTPEnabled(bool enabled) {
    globalEnabled_ = enabled;
}

std::shared_ptr<PTPClock> PTPClockManager::getClockForDomain(int domain, PTPRoleConstraint role) {
    std::lock_guard<std::mutex> lock(clocksMutex_);

    auto it = clocks_.find(domain);
    if (it != clocks_.end()) {
        return it->second;
    }

    // Create new clock for this domain
    auto clock = std::make_shared<PTPClock>(domain, role);
    clock->start();
    clocks_[domain] = clock;

    return clock;
}

void PTPClockManager::removeClock(int domain) {
    std::shared_ptr<PTPClock> clock;
    {
        std::lock_guard<std::mutex> lock(clocksMutex_);
        const auto it = clocks_.find(domain);
        if (it == clocks_.end()) return;
        clock = std::move(it->second);
        clocks_.erase(it);
    }
    // Joins its threads, so without the lock: whoever asks about another clock
    // would wait for them.
    clock->stop();
}

std::vector<int> PTPClockManager::getActiveDomains() const {
    std::lock_guard<std::mutex> lock(clocksMutex_);

    std::vector<int> domains;
    domains.reserve(clocks_.size());
    std::transform(clocks_.begin(), clocks_.end(), std::back_inserter(domains),
                   [](const auto& pair) { return pair.first; });

    return domains;
}

uint64_t PTPClockManager::getTimeForStream(const SDPSession& sdp) {
    if (!globalEnabled_) {
        return fallbackClock_->getTime();
    }

    // Extract PTP domain from SDP session
    int domain = sdp.ptpDomain;

    return getTimeForDomain(domain);
}

uint64_t PTPClockManager::getTimeForDomain(int domain) {
    if (!globalEnabled_) {
        return fallbackClock_->getTime();
    }

    std::lock_guard<std::mutex> lock(clocksMutex_);

    auto it = clocks_.find(domain);
    if (it != clocks_.end()) {
        if (const auto locked = it->second->getLockedTime()) return *locked;
    }

    // Fallback to local clock if PTP not available or not locked
    return fallbackClock_->getTime();
}

std::optional<uint64_t> PTPClockManager::getLockedTimeForDomain(int domain) const {
    if (!globalEnabled_) return std::nullopt;

    const std::unique_lock<std::mutex> lock(clocksMutex_, std::try_to_lock);
    if (!lock.owns_lock()) return std::nullopt;

    const auto it = clocks_.find(domain);
    return it != clocks_.end() ? it->second->getLockedTime() : std::nullopt;
}

uint64_t PTPClockManager::getLocalTime() const {
    return fallbackClock_->getTime();
}

PTPDiagnostics PTPClockManager::getDiagnostics(int domain) {
    std::lock_guard<std::mutex> lock(clocksMutex_);

    auto it = clocks_.find(domain);
    if (it != clocks_.end()) {
        return it->second->getDiagnostics();
    }

    return PTPDiagnostics{};
}

} // namespace AES67
