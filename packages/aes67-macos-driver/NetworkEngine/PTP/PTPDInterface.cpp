//
// PTPDInterface.cpp
// AES67 macOS Driver
// PTP Interface — bridges PTPSlave (real IEEE 1588) with the rest of the driver.
// Stub mode, with no network PTP at all, is only what the constructor is asked
// for. A slave that cannot start leaves no lock and is tried again.
//

#include "PTPDInterface.h"

#include <sys/stat.h>
#include <algorithm>
#include <chrono>
#include <iterator>
#include <thread>
#include <tuple>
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
    // For the log. Empty is detected by each port at each of its starts.
    interfaceName_ = interfaceName.empty() ? "the detected interface" : interfaceName;
    {
        std::lock_guard<std::mutex> lock(diagnosticsMutex_);
        diagnostics_.currentDomain = domain_;
    }

    if (stubMode_) {
        std::cout << "[PTPDInterface] Stub initialization for interface: "
                  << interfaceName_ << '\n';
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
        applyPTPSettings(settings_, config.slaveConfig, config.masterConfig);
        if (loopbackPorts_) {
            std::tie(config.slaveConfig.eventPort, config.slaveConfig.generalPort) = *loopbackPorts_;
            std::tie(config.masterConfig.eventPort, config.masterConfig.generalPort) = *loopbackPorts_;
            config.slaveConfig.multicastLoopback = true;
        }

        ptpArbitrator_ = std::make_unique<PTPArbitrator>(config);
        ptpArbitrator_->setMeasurementCallback(onMeasurement);

        std::cout << "[PTPDInterface] Master-capable PTP initialization for interface: "
                  << interfaceName_ << " domain=" << domain_
                  << " clockSource=" << ptpArbitrator_->clockSource().name() << '\n';
        return true;
    }

    // A daemon that is locked is preferred, now or later. Nothing else about
    // this class changes: measurements arrive through the same
    // takeMeasurement() path.
    serviceClient_ = std::make_unique<PTPServiceClient>(servicePath_);
    std::cout << "[PTPDInterface] Looks for the privileged PTP daemon at "
              << servicePath_ << '\n';

    // Slave-only mode, and what measures while there is no such daemon.
    PTPSlaveConfig config;
    config.domain = domain_;
    config.interfaceName = interfaceName;
    config.twoStepOnly = true;          // AES67 uses two-step clocks
    PTPMasterConfig unusedMasterConfig;
    applyPTPSettings(settings_, config, unusedMasterConfig);
    // The daemon's slave has the same clock identity, from the same interface,
    // and port 3. A Delay_Resp is for one of the two.
    config.portNumber = 2;
    if (loopbackPorts_) {
        config.eventPort = loopbackPorts_->first;
        config.generalPort = loopbackPorts_->second;
        config.multicastLoopback = true;
    }

    ptpSlave_ = std::make_unique<PTPSlave>(config);
    ptpSlave_->setMeasurementCallback(onMeasurement);

    std::cout << "[PTPDInterface] Real PTP initialization for interface: "
              << interfaceName_ << " domain=" << domain_ << '\n';

    return true;
}

void PTPDInterface::start() {
    if (running_) {
        return;
    }

    running_ = true;

    if (stubMode_) {
        // Stub mode: isLocked stays FALSE. The local clock fallback will be
        // used for media clock recovery instead.
        state_.offset.clear();
        state_.clockClass.store(255); // Clock class 255 = slave-only, not traceable
        {
            std::lock_guard<std::mutex> lock(diagnosticsMutex_);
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

    if (!ptpArbitrator_) return;
    clearLock();   // see startSlave()
    if (!startArbitrator()) {
        // Made for each start, as one that has been stopped does nothing more.
        arbitratorRetry_.emplace([this] { return !startArbitrator(); }, startRetryPause_);
        arbitratorRetry_->wakeLater();
    }
}

bool PTPDInterface::startArbitrator() {
    // Once it runs, getDiagnostics() has it write over what a failure says here.
    if (noteStart("PTP arbitrator", ptpArbitrator_->start())) return true;
    reportStartFailed();
    return false;
}

bool PTPDInterface::noteStart(const char* what, bool started) {
    if (!started && !startFailed_) {
        std::cerr << "[PTPDInterface] Failed to start " << what << " on " << interfaceName_
                  << " — using the local clock, and trying again every "
                  << std::chrono::duration<double>(startRetryPause_).count() << " s" << '\n';
    }
    if (started) {
        std::cout << "[PTPDInterface] " << what << " started on " << interfaceName_
                  << " domain=" << domain_ << '\n';
    }
    startFailed_ = !started;
    return started;
}

bool PTPDInterface::startSlave() {
    // Before it starts: from then on it is the one that writes. But a daemon
    // that is the source says what there is until the slave has started, and
    // one that cannot leaves that as it was.
    const bool daemonSays = source_.load() == Source::Daemon;
    if (!daemonSays) clearLock();
    if (!noteStart("PTP slave", ptpSlave_->start())) return false;
    if (daemonSays) clearLock();
    source_.store(Source::Slave);
    return true;
}

void PTPDInterface::stopSlave() {
    if (source_.load() != Source::Slave) return;
    // Its threads are joined and its sockets closed when this returns, and the
    // last it says is that there is no measurement.
    ptpSlave_->stop();

    // What it counted is not what the next one has seen.
    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    source_.store(Source::None);
    diagnostics_ = PTPDiagnostics{};
    diagnostics_.currentDomain = domain_;
}

// The daemon publishes on its own cadence; this turns each new status into
// the measurement the rest of the driver already knows how to consume, and
// drops the lock the moment the daemon goes quiet -- a stale offset must
// never read as synchronised. It is also what chooses the source, and the only
// thread that does: see the header for the rules.
void PTPDInterface::serviceLoop() {
    using Clock = std::chrono::steady_clock;
    // A daemon whose socket is there has as long to say something as one that
    // stops talking has. Without the socket there is nobody to wait for.
    struct stat info;
    const bool expected = ::stat(servicePath_.c_str(), &info) == 0 && S_ISSOCK(info.st_mode);
    Clock::time_point slaveDue =
        Clock::now() + std::chrono::milliseconds(expected ? kPTPServiceStaleMs : 0);
    std::optional<uint32_t> taken;  // the sequence of the last status

    while (serviceRunning_.load()) {
        const Clock::time_point now = Clock::now();
        PTPServiceStatus status;
        const bool answers = serviceClient_->hasFreshStatus()
                             && serviceClient_->lastStatus(&status) && status.domain == domain_;
        const bool locked = answers && status.locked != 0;

        if (!answers && source_.load() == Source::Daemon) {
            source_.store(Source::None);
            clearLock();
            slaveDue = now;
        } else if (locked ? source_.load() != Source::Daemon
                          : answers && source_.load() == Source::None) {
            stopSlave();
            source_.store(Source::Daemon);
            taken.reset();
            slaveDue = now + kDaemonLockGrace;
            std::cout << "[PTPDInterface] Reading PTP status from " << servicePath_ << '\n';
        }

        if (source_.load() == Source::Daemon) {
            if (locked) slaveDue = now + kDaemonLockGrace;
            const uint32_t sequence = status.sequence;
            if (taken != sequence) {
                taken = sequence;
                PTPMeasurement m{};
                m.offsetFromMasterNs = status.offsetNs;
                if (status.deviationKnown != 0) m.offsetDeviationNs = status.offsetDeviationNs;
                m.locked = locked;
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
        }

        if (source_.load() != Source::Slave && now >= slaveDue) {
            slaveDue = now + startRetryPause_;
            if (!startSlave() && source_.load() == Source::None) reportStartFailed();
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

    serviceRunning_.store(false);
    if (serviceThread_.joinable()) serviceThread_.join();
    if (serviceClient_) {
        serviceClient_->stop();
        stopSlave();
        source_.store(Source::None);
    } else if (ptpArbitrator_) {
        arbitratorRetry_.reset();   // before, or it would start it again
        ptpArbitrator_->stop();
    }

    clearLock();

    std::cout << "[PTPDInterface] Stopped" << '\n';
}

PTPState& PTPDInterface::getState() {
    return state_;
}

PTPDiagnostics PTPDInterface::getDiagnostics() {
    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    if (ptpArbitrator_ && ptpArbitrator_->isRunning()) {
        ptpArbitrator_->updateDiagnostics(diagnostics_);
    } else if (source_.load() == Source::Slave) {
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
    diagnostics_.isConnected = true;
    diagnostics_.isLocked = m.locked;
    diagnostics_.offsetNs = m.offsetFromMasterNs;
    diagnostics_.offsetStdDev = m.offsetDeviationNs;
    diagnostics_.frequencyOffset = m.frequencyDriftPpb / 1000.0; // ppb to ppm
    diagnostics_.masterClockID = m.grandmasterID.toString();
    diagnostics_.clockClass = m.clockClass;
    diagnostics_.clockAccuracy = m.clockAccuracy;
    diagnostics_.lastMessageTime = std::chrono::steady_clock::now();
}

void PTPDInterface::reportStartFailed() { clearLock("STUB-LOCAL-CLOCK (PTP START FAILED)"); }

void PTPDInterface::clearLock(const char* master) {
    state_.offset.clear();
    state_.frequencyDrift.store(0.0);
    state_.clockClass.store(kPtpClockClassNoMaster);
    state_.clockAccuracy.store(kPtpClockAccuracyUnknown);

    std::lock_guard<std::mutex> lock(diagnosticsMutex_);
    diagnostics_.isConnected = false;
    diagnostics_.isLocked = false;
    diagnostics_.offsetStdDev.reset();
    diagnostics_.offsetNs = 0;
    diagnostics_.frequencyOffset = 0.0;
    diagnostics_.masterClockID = master;
    diagnostics_.clockClass = kPtpClockClassNoMaster;
    diagnostics_.clockAccuracy = kPtpClockAccuracyUnknown;
}

} // namespace AES67
