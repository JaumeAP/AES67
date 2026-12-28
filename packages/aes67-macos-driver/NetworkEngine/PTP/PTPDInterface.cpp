//
// PTPDInterface.cpp
// AES67 macOS Driver
// PTP Interface — bridges PTPSlave (real IEEE 1588) with the rest of the driver.
// Falls back to stub mode when real PTP is unavailable or explicitly disabled.
//

#include "PTPDInterface.h"

#include <sys/stat.h>
#include <algorithm>
#include <chrono>
#include <iterator>
#include <thread>
#include "PTPSlave.h"
#include <iostream>

namespace AES67 {

PTPDInterface::PTPDInterface(bool useStub)
    : 
     stubMode_(useStub)
{
    // Initialize state with defaults
    state_.frequencyDrift.store(0.0);
    state_.clockClass.store(248); // Default to slave-only clock
    state_.clockAccuracy.store(0xFE); // Unknown accuracy

    // Initialize diagnostics with defaults
    diagnostics_.isConnected = false;
    diagnostics_.isLocked = false;
    diagnostics_.masterClockID = "";
    diagnostics_.currentDomain = 0;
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

    // The daemon is preferred whenever it is there, now or later. Nothing else
    // about this class changes: measurements arrive through the same
    // takeMeasurement() path.
    if (preferDaemon_) {
        serviceClient_ = std::make_unique<PTPServiceClient>(servicePath_);
        std::cout << "[PTPDInterface] Looks for the privileged PTP daemon at "
                  << servicePath_ << '\n';
    }

    // Slave-only mode, and what measures while there is no daemon.
    PTPSlaveConfig config;
    config.domain = domain_;
    config.interfaceName = interfaceName;
    config.twoStepOnly = true;          // AES67 uses two-step clocks
    PTPMasterConfig unusedMasterConfig;
    applyPTPSettings(settings_, config, unusedMasterConfig);
    // The daemon's slave has the same clock identity, from the same interface,
    // and port 1. A Delay_Resp is for one of the two.
    config.portNumber = 2;
    if (loopbackPorts_) {
        config.eventPort = loopbackPorts_->first;
        config.generalPort = loopbackPorts_->second;
        config.multicastLoopback = true;
    }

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
        state_.offset.clear();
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
        return;
    }

    if (ptpArbitrator_) {
        if (!ptpArbitrator_->start()) {
            std::cerr << "[PTPDInterface] Failed to start PTPArbitrator on "
                      << interfaceName_ << " — falling back to stub mode" << '\n';
            stubMode_ = true;
            reportStartFailed();
            return;
        }
        std::cout << "[PTPDInterface] PTPArbitrator started on "
                  << interfaceName_ << " domain=" << domain_ << '\n';
    } else if (ptpSlave_) {
        stubMode_ = !startSlave();
    }
}

bool PTPDInterface::startSlave() {
    if (!ptpSlave_->start()) {
        std::cerr << "[PTPDInterface] Failed to start PTP slave on " << interfaceName_
                  << " — using the local clock" << '\n';
        reportStartFailed();
        return false;
    }
    slaveRunning_.store(true);
    std::cout << "[PTPDInterface] PTP slave started on "
              << interfaceName_ << " domain=" << domain_ << '\n';
    return true;
}

void PTPDInterface::stopSlave() {
    if (!slaveRunning_.load()) return;
    // Its threads are joined and its sockets closed when this returns, and the
    // last it says is that there is no measurement.
    ptpSlave_->stop();

    // What it counted is not what the next one has seen.
    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    slaveRunning_.store(false);
    diagnostics_ = PTPDiagnostics{};
    diagnostics_.currentDomain = domain_;
}

// The daemon publishes on its own cadence; this turns each new status into
// the measurement the rest of the driver already knows how to consume, and
// drops the lock the moment the daemon goes quiet -- a stale offset must
// never read as synchronised. Then the slave of this process measures, until
// the daemon is back.
void PTPDInterface::serviceLoop() {
    using Clock = std::chrono::steady_clock;
    // A daemon whose socket is there has as long to say something as one that
    // stops talking has. Without the socket there is nobody to wait for.
    struct stat info;
    const bool expected = ::stat(servicePath_.c_str(), &info) == 0 && S_ISSOCK(info.st_mode);
    const Clock::time_point waitUntil =
        Clock::now() + std::chrono::milliseconds(expected ? kPTPServiceStaleMs : 0);
    bool slaveTried = false;  // once for each time that there is no daemon

    while (serviceRunning_.load()) {
        PTPServiceStatus status;
        if (serviceClient_->hasFreshStatus() && serviceClient_->lastStatus(&status)
            && status.domain == domain_) {
            const bool first = !daemonMeasures_.load();
            if (first) {
                stopSlave();
                slaveTried = false;
                daemonMeasures_.store(true);
                std::lock_guard<std::mutex> lock(diagnosticsMutex_);
                diagnostics_.isConnected = true;
                std::cout << "[PTPDInterface] Reading PTP status from " << servicePath_ << '\n';
            }
            if (first || status.sequence != lastServiceSequence_) {
                lastServiceSequence_ = status.sequence;
                PTPMeasurement m{};
                m.offsetFromMasterNs = status.offsetNs;
                if (status.deviationKnown != 0) m.offsetDeviationNs = status.offsetDeviationNs;
                m.locked = status.locked != 0;
                m.inDoubt = status.offsetInDoubt != 0;
                m.meanPathDelayNs = status.pathDelayNs;
                m.frequencyDriftPpb = status.frequencyDriftPpb;
                std::copy(std::begin(status.grandmasterIdentity),
                          std::end(status.grandmasterIdentity), m.grandmasterID.id.begin());
                m.clockClass = status.clockClass;
                m.clockAccuracy = status.clockAccuracy;
                m.valid = true;
                takeMeasurement(m);
            }
        } else {
            if (daemonMeasures_.exchange(false)) clearLock();
            if (!slaveTried && Clock::now() >= waitUntil) {
                slaveTried = true;
                startSlave();
            }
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
        daemonMeasures_.store(false);
    } else if (ptpArbitrator_) {
        ptpArbitrator_->stop();
    }
    stopSlave();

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
    } else if (slaveRunning_.load()) {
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

    // Consumed by PTPClock and the audio threads.
    state_.offset.publish({m.offsetFromMasterNs, m.offsetDeviationNs, m.locked, m.inDoubt});
    state_.frequencyDrift.store(m.frequencyDriftPpb);
    state_.clockClass.store(m.clockClass);
    state_.clockAccuracy.store(m.clockAccuracy);

    // Called from whichever thread owns the active PTP path -- PTPSlave's
    // own receive thread via the onMeasurement callback, or this class's
    // serviceLoop() thread -- while getDiagnostics() reads the same fields
    // from the HAL/Manager-app-facing thread. diagnostics_.masterClockID is
    // a std::string; an unsynchronized write racing a read/copy elsewhere is
    // undefined behavior, not just a stale value.
    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    diagnostics_.isLocked = m.locked;
    diagnostics_.offsetNs = m.offsetFromMasterNs;
    diagnostics_.offsetStdDev = m.offsetDeviationNs;
    diagnostics_.frequencyOffset = m.frequencyDriftPpb / 1000.0; // ppb to ppm
    diagnostics_.masterClockID = m.grandmasterID.toString();
    diagnostics_.clockClass = m.clockClass;
    diagnostics_.clockAccuracy = m.clockAccuracy;
    diagnostics_.lastMessageTime = std::chrono::steady_clock::now();
}

void PTPDInterface::reportStartFailed() {
    clearLock();
    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    diagnostics_.isConnected = false;
    diagnostics_.masterClockID = "STUB-LOCAL-CLOCK (PTP START FAILED)";
}

void PTPDInterface::clearLock() {
    state_.offset.clear();
    state_.frequencyDrift.store(0.0);
    state_.clockClass.store(kPtpClockClassNoMaster);
    state_.clockAccuracy.store(kPtpClockAccuracyUnknown);

    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    diagnostics_.isLocked = false;
    diagnostics_.offsetStdDev.reset();
    diagnostics_.offsetNs = 0;
    diagnostics_.frequencyOffset = 0.0;
    diagnostics_.masterClockID.clear();
    diagnostics_.clockClass = kPtpClockClassNoMaster;
    diagnostics_.clockAccuracy = kPtpClockAccuracyUnknown;
}

} // namespace AES67
