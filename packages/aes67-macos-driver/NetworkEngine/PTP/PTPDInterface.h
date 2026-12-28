#ifndef PTPD_INTERFACE_H
#define PTPD_INTERFACE_H

#include <atomic>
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

    // Returns true if running in stub mode (no real PTP synchronization).
    // When true, isLocked/clockClass values are simulated and audio will
    // NOT be synchronized to network PTP time.
    bool isStubMode() const { return stubMode_; }

    // --- Shared PTP daemon -------------------------------------------------
    //
    // When aes67ptpd is running, its status socket is read instead of
    // measuring in this process: one engine per host, surviving plugin
    // reloads, shared with anything else that wants the measurement.
    //
    // It may come later than coreaudiod, which is what a daemon that waits to
    // be approved in System Settings does, and it may go. While there is none
    // to read, or it says nothing for two seconds, is of another version or
    // measures another domain, the in-process PTPSlave does the work; the first
    // status that can be read stops that one and closes its sockets.
    //
    // For the moment that both are open they share ports 319 and 320. Each is
    // given every multicast datagram, and they are two ports of one clock (1 is
    // the daemon's, 2 this one's), so neither takes an answer meant for the
    // other. A unicast datagram reaches only the socket bound first, on macOS:
    // neither asks for any, as a Delay_Req that is sent to the group is
    // answered there (IEEE 1588-2008 sec 11.3).
    //
    // The lock goes at a handover until the other has one. A sender counts on
    // meanwhile, and finds the same clock again.
    void setServiceSocketPath(const std::string& path) { servicePath_ = path; }
    const std::string& getServiceSocketPath() const { return servicePath_; }

    // Call before init() to refuse the daemon and keep the in-process path.
    void setPreferPrivilegedDaemon(bool prefer) { preferDaemon_ = prefer; }

    // True while the daemon's statuses are what is read.
    bool isUsingPrivilegedDaemon() const { return daemonMeasures_.load(); }

    // Call before init(), for a test over loopback: other ports than 319 and
    // 320, and hearing what this host sends.
    void setLoopbackPorts(uint16_t eventPort, uint16_t generalPort) {
        loopbackPorts_ = {eventPort, generalPort};
    }

    // Set PTP domain (default 0, per AES67)
    void setDomain(int domain) { domain_ = domain; }
    int getDomain() const { return domain_; }

    // --- Master capability (opt-in) ---------------------------------------
    //
    // By default this class is exactly what it always was: a slave-only
    // PTPSlave wrapper. Calling this before init() switches it to a
    // PTPArbitrator instead — BMCA-driven, capable of becoming grandmaster
    // when nothing better is on the wire, falling back to slave when there
    // is. See PTPArbitrator.h.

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
    /// No lock, and nothing left over from the master it was with: offset,
    /// drift, identity, class or accuracy, here or in the diagnostics.
    void clearLock();
    /// The same, and says that nothing measures the network's clock.
    void reportStartFailed();
    /// Only one of the slave and the daemon's reader measures at a time: state_
    /// has one writer.
    bool startSlave();
    void stopSlave();

    PTPState state_;
    PTPDiagnostics diagnostics_;
    std::mutex diagnosticsMutex_;
    bool running_{false};
    bool stubMode_;
    int domain_{0};
    std::string interfaceName_;

    // Real PTP slave instance (null in stub mode, and null when master-capable).
    // With a daemon to look for it only runs while there is none.
    std::unique_ptr<PTPSlave> ptpSlave_;
    std::atomic<bool> slaveRunning_{false};
    std::optional<std::pair<uint16_t, uint16_t>> loopbackPorts_;  // event, general

    // Master-capable path (null unless enableMasterCapability() was called)
    bool masterCapable_{false};
    PTPMasterSettings settings_{};
    PTPClockSourceKind masterClockSourceKind_{PTPClockSourceKind::Internal};
    AudioDeviceID masterLockToDeviceID_{kAudioObjectUnknown};
    std::unique_ptr<PTPArbitrator> ptpArbitrator_;

    // Reader for the privileged daemon's status socket, and the thread that
    // turns its statuses into measurements for the rest of the driver, and has
    // the slave measure while there are none.
    void serviceLoop();
    std::unique_ptr<PTPServiceClient> serviceClient_;
    std::thread serviceThread_;
    std::atomic<bool> serviceRunning_{false};
    std::string servicePath_{kPTPServiceSocketPath};
    bool preferDaemon_{true};
    uint32_t lastServiceSequence_{0};
    std::atomic<bool> daemonMeasures_{false};
};

} // namespace AES67

#endif // PTPD_INTERFACE_H
