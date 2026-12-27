//
// PTPSlave.h
// AES67 macOS Driver
// IEEE 1588-2008 PTP Slave-Only Implementation
//
// Implements the PTP slave state machine for AES67 audio synchronization.
// Handles Sync, Follow_Up, Delay_Req, Delay_Resp message exchange on
// UDP multicast ports 319 (event) and 320 (general).
//
// This is a slave-only implementation per AES67-2018 requirements:
//   - PTP domain 0 (default)
//   - Two-step clock (Sync + Follow_Up)
//   - 8 Sync messages per second expected (125ms interval)
//   - Calculates offset and path delay using standard PTP formulas
//

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <array>
#include <chrono>

// The IEEE 1588 message types, timestamps, identities, announce data and this
// engine's configuration are plain data and live in the core:
// NetworkEngine/PTP/PTPProtocolTypes.h. What is left here is the state machine
// that owns the sockets and threads.
#include "NetworkEngine/PTP/PTPForeignMasterTable.h"
#include "NetworkEngine/PTP/PTPOffsetTracker.h"
#include "NetworkEngine/PTP/PTPProtocolTypes.h"

namespace AES67 {

// Forward declaration
struct PTPDiagnostics;


// ============================================================================
// PTPSlave — IEEE 1588 PTP Slave-Only State Machine
// ============================================================================

class PTPSlave {
public:
    explicit PTPSlave(const PTPSlaveConfig& config);
    ~PTPSlave();

    // Prevent copy/move
    PTPSlave(const PTPSlave&) = delete;
    PTPSlave& operator=(const PTPSlave&) = delete;

    // Lifecycle
    bool start();
    void stop();
    bool isRunning() const { return running_.load(std::memory_order_acquire); }

    // Status
    //
    // Locked says that the offset is known, not that it is small: this slave
    // sets no clock, so with a grandmaster on TAI it is locked and 37 s away.
    // What the offset is for is the grandmaster's time, which is this
    // machine's CLOCK_REALTIME less getOffsetNs(). Ask isLocked() before and
    // after reading it: a step takes the lock first and moves the offset next.
    bool isLocked() const { return locked_.load(std::memory_order_acquire); }
    int64_t getOffsetNs() const { return offsetNs_.load(std::memory_order_acquire); }
    /// How well the offset is followed: the standard deviation of the measured
    /// ones around the filtered one. This is the figure that is good or bad.
    int64_t getOffsetDeviationNs() const {
        return offsetDeviationNs_.load(std::memory_order_acquire);
    }
    int64_t getMeanPathDelayNs() const { return pathDelayNs_.load(std::memory_order_acquire); }
    double getFrequencyDriftPpb() const { return frequencyDriftPpb_.load(std::memory_order_acquire); }
    std::string getGrandmasterID() const;
    /// What the master announces of its grandmaster. With no master, 255 and
    /// 0xFE: the worst class there is, and accuracy unknown.
    uint8_t getClockClass() const;
    uint8_t getClockAccuracy() const;

    // What the master says it is doing, in milliseconds, or 0 when it has
    // not said anything usable yet. The sync interval is reporting only --
    // it is what the grandmaster claims to send at, not a timeout here.
    int getAdvertisedSyncIntervalMs() const {
        return advertisedSyncIntervalMs_.load(std::memory_order_relaxed);
    }
    int getAdvertisedAnnounceIntervalMs() const {
        return advertisedAnnounceIntervalMs_.load(std::memory_order_relaxed);
    }
    int getAdvertisedDelayReqIntervalMs() const {
        return advertisedDelayReqIntervalMs_.load(std::memory_order_relaxed);
    }
    // Sync messages dropped for being one-step while `twoStepOnly` is on.
    // Non-zero means a master is on this domain that this slave will not
    // follow, which looks exactly like silence unless it is counted.
    int getOneStepRejectedCount() const {
        return oneStepRejectedCount_.load(std::memory_order_relaxed);
    }
    int getSdoIdMismatchCount() const {
        return sdoIdMismatchCount_.load(std::memory_order_relaxed);
    }
    // Messages of our domain dropped for a length or a timestamp the standard
    // does not allow. A master whose messages are all like that looks like
    // silence as well.
    int getMalformedCount() const {
        return malformedCount_.load(std::memory_order_relaxed);
    }

    // Peer-delay counters. The link delay itself is getMeanPathDelayNs():
    // in peer-to-peer mode that is what the Pdelay exchange measured.
    int getPdelayReqSentCount() const {
        return pdelayReqSentCount_.load(std::memory_order_relaxed);
    }
    int getPdelayRespCount() const {
        return pdelayRespCount_.load(std::memory_order_relaxed);
    }
    int getPdelayRespFollowUpCount() const {
        return pdelayRespFollowUpCount_.load(std::memory_order_relaxed);
    }
    int getPdelayReqAnsweredCount() const {
        return pdelayReqAnsweredCount_.load(std::memory_order_relaxed);
    }

    // Milliseconds for a logMessageInterval, or 0 when it is unusable
    // (0x7F, "sending stopped", or outside the configured bounds).
    int logIntervalToMs(int8_t logInterval) const;

    /// Called after every Sync, and with `valid` false when the master those
    /// measurements came from is lost or replaced or this slave stops: no lock
    /// and no offset holds from then on until the next valid one.
    void setMeasurementCallback(PTPMeasurementCallback cb);

    /// This port's identity: the clock identity built from the interface MAC
    /// by start(), and the configured port number, which is set from
    /// construction. Zero clock identity means start() has not run.
    const PTPPortIdentity& getPortIdentity() const { return selfPortId_; }

    /// Feeds one PTP message in as if it had arrived on the event socket
    /// (319) or the general one (320) at `receiveTimeNs`. Everything a real
    /// datagram goes through it goes through: the profile and domain checks,
    /// then the same handler.
    ///
    /// This exists so a grandmaster's traffic can be replayed against this
    /// slave without a network — see Tests/TestPTPMasterBoxInterop.cpp, which
    /// drives it with the bytes the AES67-MasterBox emits. Nothing inside the
    /// driver calls it.
    ///
    /// The filters behind it belong to the receive thread and no mutex guards
    /// them. On a slave that has not been started there is no such thread. On
    /// one that has, the caller stands in for it: no datagram may reach the
    /// sockets and no Announce may time out while this runs.
    void deliverMessage(const uint8_t* data, size_t len, uint64_t receiveTimeNs,
                        bool onEventSocket);

    /// 34 octets of header and 10 of originTimestamp.
    using DelayReqMessage = std::array<uint8_t, 44>;

    /// Records a Delay_Req that leaves now and returns it ready to send: from
    /// here on its Delay_Resp is waited for. Nothing while there is no
    /// complete Sync of the parent to measure the answer with.
    ///
    /// `now` is read once, as the last thing done, for t3: whatever it took to
    /// get here, the lock included, is not time on the wire. It is called with
    /// exchangeMutex_ held.
    ///
    /// The request thread sends what this returns. With deliverMessage() it
    /// replays a whole delay exchange on a slave that has not been started,
    /// with the times the caller chooses.
    std::optional<DelayReqMessage> beginDelayReq(const std::function<uint64_t()>& now);

    /// 34 octets of header, 10 of originTimestamp and 10 reserved.
    using PdelayReqMessage = std::array<uint8_t, 54>;

    /// The same for a Pdelay_Req, which asks the neighbour and needs no
    /// parent. `now` is read once, last, with pdelayMutex_ held.
    PdelayReqMessage beginPdelayReq(const std::function<uint64_t()>& now);

    // Update diagnostics structure (thread-safe)
    void updateDiagnostics(PTPDiagnostics& diag) const;

private:
    // Socket management
    bool createSockets();
    void closeSockets();

    // Main receive thread
    void receiveThread();

    // Delay request thread
    void delayReqThread();

    // Message parsing
    bool parseHeader(const uint8_t* data, size_t len, PTPHeader& header);
    /// One received message, checked and routed. Both sockets and
    /// deliverMessage() come through here, so a check added for one is a
    /// check added for all of them.
    void dispatchMessage(const uint8_t* data, size_t len, uint64_t receiveTimeNs,
                         bool onEventSocket);
    bool parseTimestamp(const uint8_t* data, size_t offset, PTPTimestamp& ts);
    void parseClockIdentity(const uint8_t* data, size_t offset, PTPClockIdentity& id);
    void parsePortIdentity(const uint8_t* data, size_t offset, PTPPortIdentity& pid);

    /// Whether `sender` is the port of the master this slave has chosen. No
    /// master chosen, no sender qualifies. Takes and releases masterMutex_.
    bool isFromParent(const PTPPortIdentity& sender) const;
    /// Follows the best master alive at `now`, or none, and reports it when
    /// that leaves the last one behind. After every Announce and whenever one
    /// may have expired. Call it holding neither masterMutex_ nor
    /// callbackMutex_: it takes them in turn.
    void followBestMaster(std::chrono::steady_clock::time_point now);
    /// The master is gone: from here on nothing of it is reported, by any
    /// getter. Forgets it and everything measured against it: exchanges in
    /// flight, advertised intervals, filters, offset, drift and lock. Called
    /// when it is lost or replaced, by start() and by stop(). Call it holding
    /// masterMutex_; it takes exchangeMutex_, the only place where the two are
    /// held together. The filter state is the receive thread's own.
    void forgetParent();
    /// Forgets the path delay and its history, whichever mechanism measured it.
    void resetPathDelay();
    /// Only the history: the delay in use stays until the next is measured.
    void clearDelayHistory();

    // Message handling. dispatchMessage() has checked the length by then.
    void handleSync(const PTPHeader& header, const uint8_t* data,
                    uint64_t receiveTimeNs);
    void handleFollowUp(const PTPHeader& header, const uint8_t* data);
    void handleDelayResp(const PTPHeader& header, const uint8_t* data);
    void handleAnnounce(const PTPHeader& header, const uint8_t* data);
    /// Records lastSync_ from the message that carries t1, a one-step Sync or
    /// a Follow_Up. False when its timestamp is unusable. Call it holding
    /// exchangeMutex_.
    bool completeSync(const uint8_t* data, int64_t followUpCorrection);

    // Delay_Req transmission
    bool sendDelayReq();

    // Peer delay (IEEE 1588-2008 sec 11.4).
    bool sendPdelayReq();
    bool sendPdelayResp(const PTPHeader& request, uint64_t receiptTimeNs);
    void handlePdelayReq(const PTPHeader& header, uint64_t receiveTimeNs);
    void handlePdelayResp(const PTPHeader& header, const uint8_t* data,
                          uint64_t receiveTimeNs);
    void handlePdelayRespFollowUp(const PTPHeader& header, const uint8_t* data);
    // linkDelay = ((t4 - t1) - (t3 - t2) - corrections) / 2, filtered and
    // published as the path delay the offset arithmetic uses.
    void completePdelay(int64_t t3MinusT2Ns, int64_t followUpCorrection);
    void storeFilteredPathDelay(int64_t delayNs);

    // A Sync whose t1 and t2 are both known, t1 with the corrections already
    // added. Kept as one value so that a t2 is never paired with the t1 of
    // another Sync.
    struct SyncExchange {
        int64_t t1Ns{0};
        int64_t t2Ns{0};
        bool valid{false};
    };

    // Offset of a complete Sync: t2 - t1 - meanPathDelay. Once per Sync.
    void calculateOffset(const SyncExchange& sync);
    /// Forgets what a step of either clock may have spoiled. Takes and
    /// releases exchangeMutex_.
    void startAgainAfterStep(int64_t nowNs);
    void updateDrift(int64_t nowNs);

    /// Hands the present values to the measurement callback. Takes
    /// masterMutex_ and callbackMutex_ in turn: call it holding neither.
    void reportMeasurement(bool valid);

    // Get current system time in nanoseconds
    static uint64_t getSystemTimeNs();

    // Get MAC address of the configured interface
    bool getInterfaceMAC(uint8_t mac[6]) const;

    // Configuration
    PTPSlaveConfig config_;

    // Sockets
    int eventSocket_{-1};    // UDP port 319 (Sync, Delay_Req, Delay_Resp)
    int generalSocket_{-1};  // UDP port 320 (Follow_Up, Announce)

    // Our clock identity
    PTPPortIdentity selfPortId_;

    // Thread management
    std::thread receiveThread_;
    std::thread delayReqThread_;
    std::atomic<bool> running_{false};

    // Measurement callback
    PTPMeasurementCallback measurementCallback_;
    mutable std::mutex callbackMutex_;

    // ---- PTP State ----

    // Current master (from Announce/BMCA)
    mutable std::mutex masterMutex_;
    std::optional<PTPAnnounceData> currentMaster_;
    PTPForeignMasterTable foreignMasters_;   // currentMaster_ is its best

    // The Sync and the Delay_Req exchanges in flight. One mutex for both: a
    // Delay_Req takes the last Sync with it.
    std::mutex exchangeMutex_;

    // Sync state: waiting for Follow_Up with matching sequenceId
    uint16_t lastSyncSequenceId_{0};
    uint64_t t2_receiveTimeNs_{0};        // Our receive time of Sync message
    bool waitingForFollowUp_{false};
    int64_t syncCorrectionField_{0};      // Correction from Sync message
    SyncExchange lastSync_;               // The last one complete

    // Delay_Req state
    uint16_t delayReqSequenceId_{0};
    uint64_t t3_delayReqSendTimeNs_{0};   // Our send time of Delay_Req
    bool waitingForDelayResp_{false};
    SyncExchange delayReqSync_;           // The Sync that preceded that Delay_Req

    // Computed values (atomics for lock-free reading from other threads)
    std::atomic<int64_t> offsetNs_{0};
    std::atomic<int64_t> offsetDeviationNs_{0};
    std::atomic<int64_t> pathDelayNs_{0};
    std::atomic<double> frequencyDriftPpb_{0.0};
    std::atomic<bool> locked_{false};

    // The filter of t2 - t1 and the lock, the receive thread's own.
    PTPOffsetTracker offsets_;

    // Path delay filtering

    /// No network this slave can follow a master over takes a second: light
    /// goes round the Earth seven times in one.
    static constexpr int64_t kMaxPathDelayNs = 1000000000;
    static constexpr size_t kDelayFilterSize = 8;
    std::array<int64_t, kDelayFilterSize> delayHistory_;
    size_t delayHistoryIndex_{0};
    size_t delayHistoryCount_{0};

    // When frequencyDriftPpb_ was last updated, by this machine's clock.
    int64_t lastDriftTimeNs_{0};

    // Statistics
    std::atomic<int> syncCount_{0};
    std::atomic<int> followUpCount_{0};
    std::atomic<int> delayReqSentCount_{0};
    std::atomic<int> delayRespCount_{0};
    std::atomic<int> announceCount_{0};
    std::atomic<int> domainMismatchCount_{0};
    std::atomic<int> oneStepRejectedCount_{0};
    std::atomic<int> sdoIdMismatchCount_{0};
    std::atomic<int> malformedCount_{0};
    std::atomic<int> pdelayReqSentCount_{0};
    std::atomic<int> pdelayRespCount_{0};
    std::atomic<int> pdelayRespFollowUpCount_{0};
    std::atomic<int> pdelayReqAnsweredCount_{0};

    // Peer-delay exchange in flight, all touched only by the receive and
    // request threads under pdelayMutex_.
    std::mutex pdelayMutex_;
    uint16_t pdelayReqSequenceId_{0};
    uint64_t t1_pdelayReqSendTimeNs_{0};
    uint64_t t4_pdelayRespReceiveTimeNs_{0};
    PTPTimestamp t2_pdelayRequestReceipt_;
    int64_t pdelayRespCorrectionField_{0};
    bool waitingForPdelayResp_{false};
    bool waitingForPdelayFollowUp_{false};

    // Intervals as advertised by the master, in milliseconds; 0 until one
    // has been heard, in which case the configured value stands.
    std::atomic<int> advertisedDelayReqIntervalMs_{0};
    std::atomic<int> advertisedAnnounceIntervalMs_{0};
    std::atomic<int> advertisedSyncIntervalMs_{0};
};

} // namespace AES67
