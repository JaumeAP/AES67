//
// PTPDInterface.cpp
// AES67 macOS Driver
// PTP Interface — bridges PTPSlave (real IEEE 1588) with the rest of the driver.
// Falls back to stub mode when real PTP is unavailable or explicitly disabled.
//

#include "PTPDInterface.h"

#include <sys/stat.h>
#include <thread>
#include "PTPSlave.h"
#include <iostream>

namespace AES67 {

PTPDInterface::PTPDInterface(bool useStub)
    : 
     stubMode_(useStub)
{
    // Initialize state with defaults
    state_.masterOffsetNs.store(0);
    state_.frequencyDrift.store(0.0);
    state_.isLocked.store(false);
    state_.clockClass.store(248); // Default to slave-only clock
    state_.clockAccuracy.store(0xFE); // Unknown accuracy
    state_.offsetNs.store(0);

    // Initialize diagnostics with defaults
    diagnostics_.isConnected = false;
    diagnostics_.isLocked = false;
    diagnostics_.masterClockID = "";
    diagnostics_.currentDomain = 0;
    diagnostics_.currentOffset = 0.0;
}

PTPDInterface::~PTPDInterface() {
    stop();
}

void PTPDInterface::enableMasterCapability(PTPClockSourceKind clockSourceKind,
                                            AudioDeviceID lockToDeviceID) {
    masterCapable_ = true;
    masterClockSourceKind_ = clockSourceKind;
    masterLockToDeviceID_ = lockToDeviceID;
}

bool PTPDInterface::init(const std::string& interfaceName) {
    interfaceName_ = interfaceName;

    if (stubMode_) {
        std::cout << "[PTPDInterface] Stub initialization for interface: "
                  << interfaceName << '\n';
        std::cout << "[PTPDInterface] NOTE: PTP synchronization not available - using local clock"
                  << '\n';
        return true;
    }

    const auto onMeasurement = [this](const PTPMeasurement& m) { takeMeasurement(m); };

    if (masterCapable_) {
        PTPArbitratorConfig config;
        config.domain = domain_;
        config.interfaceName = interfaceName;
        config.clockSourceKind = masterClockSourceKind_;
        config.lockToDeviceID = masterLockToDeviceID_;
        // The arbitrator builds its own slave; what the installation set
        // reaches the master half here and the slave half inside it.
        PTPSlaveConfig arbitratorSlaveConfig;
        applyPTPSettings(settings_, arbitratorSlaveConfig, config.masterConfig);
        config.slaveConfig = arbitratorSlaveConfig;

        ptpArbitrator_ = std::make_unique<PTPArbitrator>(config);
        ptpArbitrator_->setMeasurementCallback(onMeasurement);

        std::cout << "[PTPDInterface] Master-capable PTP initialization for interface: "
                  << interfaceName << " domain=" << domain_
                  << " clockSource=" << ptpArbitrator_->clockSource().name() << '\n';
        return true;
    }

    // The daemon owns the host's PTP sockets; prefer it when its socket is
    // there rather than starting a second engine here. Nothing else about
    // this class changes: measurements arrive through the same
    // onPTPMeasurement() path.
    if (preferDaemon_) {
        struct stat info;
        if (::stat(servicePath_.c_str(), &info) == 0 && S_ISSOCK(info.st_mode)) {
            serviceClient_ = std::make_unique<PTPServiceClient>(servicePath_);
            std::cout << "[PTPDInterface] Using the privileged PTP daemon at "
                      << servicePath_ << " for interface " << interfaceName
                      << " domain=" << domain_ << '\n';
            return true;
        }
    }

    // Slave-only mode.
    PTPSlaveConfig config;
    config.domain = domain_;
    config.interfaceName = interfaceName;
    config.twoStepOnly = true;          // AES67 uses two-step clocks
    PTPMasterConfig unusedMasterConfig;
    applyPTPSettings(settings_, config, unusedMasterConfig);

    ptpSlave_ = std::make_unique<PTPSlave>(config);
    ptpSlave_->setMeasurementCallback(onMeasurement);

    std::cout << "[PTPDInterface] Real PTP initialization for interface: "
              << interfaceName << " domain=" << domain_ << '\n';

    return true;
}

void PTPDInterface::start() {
    if (running_) {
        return;
    }

    running_ = true;
    {
        std::lock_guard<std::mutex> lock(diagnosticsMutex_);
        diagnostics_.isConnected = true;
    }

    if (stubMode_) {
        // Stub mode: isLocked stays FALSE. The local clock fallback will be
        // used for media clock recovery instead.
        state_.isLocked.store(false);
        state_.clockClass.store(255); // Clock class 255 = slave-only, not traceable
        {
            std::lock_guard<std::mutex> lock(diagnosticsMutex_);
            // isConnected was set true just above, unconditionally, before
            // stubMode_ was known -- stub mode is exactly "no PTP
            // connection at all", so it has to come back down here or the
            // Manager app reports a connection to a master that was never
            // there.
            diagnostics_.isConnected = false;
            diagnostics_.isLocked = false;
            diagnostics_.masterClockID = "STUB-LOCAL-CLOCK (NOT SYNCHRONIZED)";
        }

        std::cerr << "[PTPDInterface] WARNING: PTP STUB MODE - clock is NOT synchronized. "
                  << "Using local clock fallback for media clock recovery. "
                  << "Multi-device sync will not work." << '\n';
        return;
    }

    // Start whichever real path we were init()'d with
    if (serviceClient_) {
        serviceClient_->start();
        serviceRunning_.store(true);
        serviceThread_ = std::thread(&PTPDInterface::serviceLoop, this);
        std::cout << "[PTPDInterface] Reading PTP status from "
                  << servicePath_ << '\n';
        return;
    }

    if (ptpArbitrator_) {
        if (!ptpArbitrator_->start()) {
            std::cerr << "[PTPDInterface] Failed to start PTPArbitrator on "
                      << interfaceName_ << " — falling back to stub mode" << '\n';
            stubMode_ = true;
            state_.isLocked.store(false);
            state_.clockClass.store(255);
            {
                std::lock_guard<std::mutex> lock(diagnosticsMutex_);
                diagnostics_.isConnected = false;
                diagnostics_.isLocked = false;
                diagnostics_.masterClockID = "STUB-LOCAL-CLOCK (PTP START FAILED)";
            }
            return;
        }
        std::cout << "[PTPDInterface] PTPArbitrator started on "
                  << interfaceName_ << " domain=" << domain_ << '\n';
    } else if (ptpSlave_) {
        if (!ptpSlave_->start()) {
            // Failed to start real PTP — fall back to stub mode
            std::cerr << "[PTPDInterface] Failed to start PTP slave on "
                      << interfaceName_ << " — falling back to stub mode" << '\n';
            stubMode_ = true;
            state_.isLocked.store(false);
            state_.clockClass.store(255);
            {
                std::lock_guard<std::mutex> lock(diagnosticsMutex_);
                diagnostics_.isConnected = false;
                diagnostics_.isLocked = false;
                diagnostics_.masterClockID = "STUB-LOCAL-CLOCK (PTP START FAILED)";
            }
            return;
        }

        std::cout << "[PTPDInterface] PTP slave started on "
                  << interfaceName_ << " domain=" << domain_ << '\n';
    }
}


// The daemon publishes on its own cadence; this turns each new status into
// the measurement the rest of the driver already knows how to consume, and
// drops the lock the moment the daemon goes quiet -- a stale offset must
// never read as synchronised.
void PTPDInterface::serviceLoop() {
    while (serviceRunning_.load()) {
        PTPServiceStatus status;
        if (serviceClient_->lastStatus(&status)
            && serviceClient_->hasFreshStatus()
            && status.sequence != lastServiceSequence_) {
            lastServiceSequence_ = status.sequence;
            onPTPMeasurement(status.offsetNs, status.offsetDeviationNs, status.pathDelayNs,
                             status.frequencyDriftPpb, status.clockClass,
                             status.clockAccuracy, status.locked != 0,
                             serviceClient_->getGrandmasterID());
        } else if (!serviceClient_->hasFreshStatus()) {
            clearLock();
        }
        std::this_thread::sleep_for(
            std::chrono::milliseconds(kPTPServiceHeartbeatMs / 2));
    }
}

void PTPDInterface::stop() {
    if (!running_) {
        return;
    }

    running_ = false;

    if (serviceClient_) {
        serviceRunning_.store(false);
        if (serviceThread_.joinable()) serviceThread_.join();
        serviceClient_->stop();
    } else if (ptpArbitrator_) {
        ptpArbitrator_->stop();
    } else if (ptpSlave_) {
        ptpSlave_->stop();
    }

    clearLock();
    {
        std::lock_guard<std::mutex> lock(diagnosticsMutex_);
        diagnostics_.isConnected = false;
    }

    std::cout << "[PTPDInterface] Stopped" << '\n';
}

PTPState& PTPDInterface::getState() {
    return state_;
}

PTPDiagnostics PTPDInterface::getDiagnostics() {
    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    if (ptpArbitrator_ && !stubMode_) {
        ptpArbitrator_->updateDiagnostics(diagnostics_);
    } else if (ptpSlave_ && !stubMode_) {
        ptpSlave_->updateDiagnostics(diagnostics_);
    }
    return diagnostics_;
}

PTPRole PTPDInterface::getRole() const {
    return ptpArbitrator_ ? ptpArbitrator_->role() : PTPRole::Slave;
}

void PTPDInterface::takeMeasurement(const PTPMeasurement& m) {
    if (!m.valid) {
        clearLock();
        return;
    }
    onPTPMeasurement(m.offsetFromMasterNs, m.offsetDeviationNs, m.meanPathDelayNs,
                     m.frequencyDriftPpb,
                     m.clockClass, m.clockAccuracy,
                     true, // We received a valid measurement
                     m.grandmasterID.toString());
}

// The lock first: whoever reads this state adds the offset only while locked.
void PTPDInterface::clearLock() {
    state_.isLocked.store(false);
    state_.masterOffsetNs.store(0);
    state_.offsetNs.store(0);
    state_.frequencyDrift.store(0.0);
    state_.clockClass.store(kPtpClockClassNoMaster);
    state_.clockAccuracy.store(kPtpClockAccuracyUnknown);

    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    diagnostics_.isLocked = false;
    diagnostics_.currentOffset = 0.0;
    diagnostics_.offsetStdDev = 0.0;
    diagnostics_.offsetNs = 0;
    diagnostics_.frequencyOffset = 0.0;
    diagnostics_.masterClockID.clear();
    diagnostics_.clockClass = kPtpClockClassNoMaster;
    diagnostics_.clockAccuracy = kPtpClockAccuracyUnknown;
}

void PTPDInterface::onPTPMeasurement(int64_t offsetNs, int64_t deviationNs,
                                      int64_t pathDelayNs,
                                      double driftPpb, uint8_t clockClass,
                                      uint8_t clockAccuracy, bool locked,
                                      const std::string& grandmasterID) {
    // Lock state is determined by whichever slave-side path is active — only
    // update if it says locked.
    bool nowLocked;
    if (ptpArbitrator_) {
        nowLocked = ptpArbitrator_->isSlaveLocked();
    } else if (ptpSlave_) {
        nowLocked = ptpSlave_->isLocked();
    } else {
        // Daemon path: there is no local slave to ask, and the `locked`
        // argument is the daemon's own answer. Ignoring it here is what made
        // a measurement from the daemon arrive without ever setting the lock.
        nowLocked = locked;
    }

    // Update atomic state (consumed by PTPClock and audio threads). A lock
    // that is lost goes before the offset changes and one that is won comes
    // after: a clock that was set moves the offset by seconds, and the new one
    // under the old lock would be a time that never was.
    if (!nowLocked) state_.isLocked.store(false);
    state_.masterOffsetNs.store(offsetNs);
    state_.frequencyDrift.store(driftPpb);
    state_.offsetNs.store(static_cast<uint64_t>(std::abs(offsetNs)));
    state_.clockClass.store(clockClass);
    state_.clockAccuracy.store(clockAccuracy);
    if (nowLocked) state_.isLocked.store(true);

    // Called from whichever thread owns the active PTP path -- PTPSlave's
    // own receive thread via the onMeasurement callback, or this class's
    // serviceLoop() thread -- while getDiagnostics() reads the same fields
    // from the HAL/Manager-app-facing thread. diagnostics_.masterClockID is
    // a std::string; an unsynchronized write racing a read/copy elsewhere is
    // undefined behavior, not just a stale value.
    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    diagnostics_.isLocked = nowLocked;
    diagnostics_.currentOffset = static_cast<double>(offsetNs);
    diagnostics_.offsetNs = offsetNs;
    diagnostics_.offsetStdDev = static_cast<double>(deviationNs);
    diagnostics_.frequencyOffset = driftPpb / 1000.0; // ppb to ppm
    diagnostics_.masterClockID = grandmasterID;
    diagnostics_.clockClass = clockClass;
    diagnostics_.clockAccuracy = clockAccuracy;
    diagnostics_.lastMessageTime = std::chrono::steady_clock::now();
}

} // namespace AES67
