#ifndef PTPD_INTERFACE_H
#define PTPD_INTERFACE_H

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "PTPArbitrator.h"
#include "NetworkEngine/PTP/PTPSettingsMapping.h"
#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPLockedOffset.h"
#include "NetworkEngine/RepeatingTask.h"
#include "PTPService.h"

namespace AES67 {

// Forward declaration
class PTPSlave;

struct PTPState {
    PTPLockedOffset offset;                // offsetFromMaster: Local Time - PTP Time
    std::atomic<double> frequencyDrift;    // Parts per billion drift
    std::atomic<int> clockClass;           // PTP clock class
    std::atomic<int> clockAccuracy;        // PTP clock accuracy
};

class PTPDInterface {
public:
    /**
     * Construct the PTP interface.
     * @param useStub If true, operate in stub mode (no network PTP).
     *                If false (default), attempt real IEEE 1588 PTP synchronization.
     */
    explicit PTPDInterface(bool useStub = false);
    ~PTPDInterface();

    /// The dataset the installation configured. Call before init(): it is
    /// read when the engines are built. Absent a call, every value stays
    /// where the code had it.
    void setSettings(const PTPMasterSettings& settings) { settings_ = settings; }

    bool init(const std::string& interfaceName);
    void start();
    void stop();

    PTPState& getState();

    // Get diagnostic information: a snapshot, not a live reference.
    // diagnostics_ is written from whichever thread calls
    // takeMeasurement() -- PTPSlave's own receive thread via the
    // onMeasurement callback, or this class's own serviceLoop() thread --
    // while this is called from the HAL/Manager-app-facing thread that
    // reads PTP status for display. A reference into a mutex-protected
    // member would let the caller read it outside the lock; a copy taken
    // under the lock is the only version of "the current diagnostics" that
    // means anything once two threads are involved.
    PTPDiagnostics getDiagnostics();

    // Returns true if running in stub mode, which the constructor is asked for.
    // Nothing measures the network's clock then, nor will. A slave or an
    // arbitrator that could not start is tried again, and is not this.
    bool isStubMode() const { return stubMode_; }

    // --- Shared PTP daemon -------------------------------------------------
    //
    // When aes67ptpd is running, its status socket is read instead of
    // measuring in this process: one engine per host, surviving plugin
    // reloads, shared with anything else that wants the measurement.
    //
    // It may come later than coreaudiod, which is what a daemon that waits to
    // be approved in System Settings does, it may go, and it may be on an
    // interface where there is no master. So one of the two is the source, by
    // these rules:
    //
    // - A daemon that is locked is, whatever the in-process PTPSlave has. That
    //   one stops, and closes its sockets.
    // - One that says nothing for two seconds, is of another version or measures
    //   another domain is not: the slave starts at once.
    // - One that answers and has no lock keeps its place for kDaemonLockGrace,
    //   and then the slave starts. It does not take the place of a slave that
    //   runs, locked or not.
    // - A slave that cannot start is tried again every kStartRetryPause.
    //
    // So the slave runs while it is the source and at no other time, but for
    // the source changing when a daemon locks, when one has had no lock for
    // that long, and when one goes silent; with a daemon's socket there, the
    // slave first waits kPTPServiceStaleMs, two seconds, at the start. Two
    // that are locked to different grandmasters are not compared: the
    // daemon's is the one of this host, that its other readers follow too. A
    // sender on the air then moves to it once, as when a grandmaster changes.
    //
    // While both are open they share ports 319 and 320. Each is
    // given every multicast datagram, and they are two ports of one clock (1 is
    // the daemon's, 2 this one's), so neither takes an answer meant for the
    // other. A unicast datagram reaches only the socket bound first, on macOS:
    // neither asks for any, as a Delay_Req that is sent to the group is
    // answered there (IEEE 1588-2008 sec 11.3).
    //
    // The lock goes when the slave takes over, until it has its own. A sender
    // counts on meanwhile, and finds the same clock again.
    void setServiceSocketPath(const std::string& path) { servicePath_ = path; }
    const std::string& getServiceSocketPath() const { return servicePath_; }

    // True while the daemon's statuses are what is measured by.
    bool isUsingPrivilegedDaemon() const { return source_.load() == Source::Daemon; }

    // Call before init(), for a test over loopback: other ports than 319 and
    // 320, and hearing what this host sends.
    void setLoopbackPorts(uint16_t eventPort, uint16_t generalPort) {
        loopbackPorts_ = {eventPort, generalPort};
    }

    /// How long a daemon that answers may go without a lock.
    static constexpr std::chrono::milliseconds kDaemonLockGrace{5000};
    /// How long after one attempt to start the slave or the arbitrator the next
    /// one comes.
    static constexpr std::chrono::milliseconds kStartRetryPause{5000};
    /// Call before init(), for a test that does not wait that long.
    void setStartRetryPause(std::chrono::milliseconds pause) { startRetryPause_ = pause; }

    // Set PTP domain (default 0, per AES67)
    void setDomain(int domain) { domain_ = domain; }
    int getDomain() const { return domain_; }

    // --- Master capability (opt-in) ---------------------------------------
    //
    // By default this class is exactly what it always was: a slave-only
    // PTPSlave wrapper. Calling this before init() switches it to a
    // PTPArbitrator instead — BMCA-driven, capable of becoming grandmaster
    // when nothing better is on the wire, falling back to slave when there
    // is. See PTPArbitrator.h. One that cannot start is tried again every
    // kStartRetryPause, as a slave is.

    /// Must be called before init(). clockSourceKind/lockToDeviceID pick
    /// what a Master role would advertise as its own clock (see
    /// PTPArbitratorConfig) — irrelevant if BMCA never elects us master.
    void enableMasterCapability(PTPClockSourceKind clockSourceKind,
                                 AudioDeviceID lockToDeviceID = kAudioObjectUnknown);

    bool isMasterCapable() const { return masterCapable_; }

    /// Valid once running: Master or Slave. Meaningless in stub mode or
    /// before start().
    PTPRole getRole() const;

    /// What the in-process slave calls with each measurement, and the daemon's
    /// reader with each status. One that is not valid says that the master is
    /// gone, and takes the lock and the offset away. Public so that a test can
    /// hand one in without a master.
    void takeMeasurement(const PTPMeasurement& m);

private:
    /// Who calls takeMeasurement(): one at a time, as state_ has one writer.
    /// With an arbitrator, and in stub mode, always None.
    enum class Source { None, Slave, Daemon };

    /// No lock, and nothing left over from the master it was with: offset,
    /// drift, identity, class or accuracy, here or in the diagnostics, which
    /// say `master` for one.
    void clearLock(const char* master = "");
    /// The same, and says that nothing measures the network's clock.
    void reportStartFailed();
    /// These two are for serviceLoop(), and for stop() once that has ended. The
    /// source changes to and from Slave in them only.
    bool startSlave();
    void stopSlave();
    /// For start(), and for arbitratorRetry_ after it. Says when it failed.
    bool startArbitrator();
    /// Logs how a start went, a failure the first time only, and hands it back.
    bool noteStart(const char* what, bool started);

    PTPState state_;
    PTPDiagnostics diagnostics_;
    std::mutex diagnosticsMutex_;
    bool running_{false};
    bool stubMode_;
    int domain_{0};
    std::string interfaceName_;

    // Real PTP slave instance (null in stub mode, and null when master-capable).
    // It runs while it is the source.
    std::unique_ptr<PTPSlave> ptpSlave_;
    std::atomic<Source> source_{Source::None};
    bool startFailed_{false};  // the last time, so it has been said
    std::chrono::milliseconds startRetryPause_{kStartRetryPause};
    std::optional<std::pair<uint16_t, uint16_t>> loopbackPorts_;  // event, general

    // Master-capable path (null unless enableMasterCapability() was called)
    bool masterCapable_{false};
    PTPMasterSettings settings_{};
    PTPClockSourceKind masterClockSourceKind_{PTPClockSourceKind::Internal};
    AudioDeviceID masterLockToDeviceID_{kAudioObjectUnknown};
    std::unique_ptr<PTPArbitrator> ptpArbitrator_;
    std::optional<RepeatingTask> arbitratorRetry_;  // from a start that failed until stop()

    // Reader for the privileged daemon's status socket, and the thread that
    // turns its statuses into measurements for the rest of the driver, and
    // chooses between it and the slave.
    void serviceLoop();
    std::unique_ptr<PTPServiceClient> serviceClient_;
    std::thread serviceThread_;
    std::atomic<bool> serviceRunning_{false};
    std::string servicePath_{kPTPServiceSocketPath};
};

} // namespace AES67

#endif // PTPD_INTERFACE_H
