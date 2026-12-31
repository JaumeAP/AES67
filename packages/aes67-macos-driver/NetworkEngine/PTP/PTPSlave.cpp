//
// PTPSlave.cpp
// AES67 macOS Driver
// IEEE 1588-2008 PTP Slave-Only Implementation
//
// Implements the four-timestamp offset calculation:
//   t1 = Sync origin timestamp (from Follow_Up in two-step mode)
//   t2 = Sync receive timestamp (our local clock when Sync arrives)
//   t3 = Delay_Req send timestamp (our local clock when we send Delay_Req)
//   t4 = Delay_Req receive timestamp (from Delay_Resp)
//
//   pathDelay = ((t2 - t1) + (t4 - t3)) / 2   once per Delay_Resp
//   offset    = (t2 - t1) - pathDelay         once per Sync
//
// (IEEE 1588-2008 sec 11.2 and 11.3.2, with the correctionFields added to t1
// and subtracted from t4.)
//

#include "PTPSlave.h"
#include "Profiles/PtpIntervals.h"
#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/LinkLayerAddress.h"
#include "NetworkEngine/NetworkInterfaceDetection.h"

#include <cerrno>
#include <cstring>
#include <sstream>
#include <iomanip>
#include <iostream>
#include <chrono>

namespace AES67 {

// ============================================================================
// IEEE 1588 Constants
// ============================================================================

namespace {
    constexpr size_t kMinPdelayRespSize = 54;
    constexpr size_t kRequestingPortOffset = 44;

    // PTP header size (IEEE 1588-2008 Section 13.3)
    constexpr size_t kPTPHeaderSize = 34;

    // Message body offsets (after header)
    constexpr size_t kTimestampOffset = 34;  // Origin/receive timestamp starts at byte 34

    // PTP version
    constexpr uint8_t kPTPVersion = 2;

    // Flag field bits
    constexpr uint16_t kFlagTwoStep = 0x0200;

    // Announce timeout multiplier is configured via PTPSlaveConfig::announceTimeoutMultiplier

    // What is reported of a master, and of having none.
    uint8_t clockClassOf(const std::optional<PTPAnnounceData>& master) {
        return master ? master->dataset.clockClass : kPtpClockClassNoMaster;
    }
    uint8_t clockAccuracyOf(const std::optional<PTPAnnounceData>& master) {
        return master ? master->dataset.clockAccuracy : kPtpClockAccuracyUnknown;
    }
}

// PTPClockIdentity's toString() and fromMAC() were here. The type is declared
// in the core (NetworkEngine/PTP/PTPProtocolTypes.h) and its definitions now
// live there too, in PTPProtocolTypes.cpp: anything else that includes the
// header was linking against a definition inside this package.

// ============================================================================
// PTPSlave Construction / Destruction
// ============================================================================

PTPSlave::PTPSlave(const PTPSlaveConfig& config)
    : config_(config)
     
{
    // The port number is configuration, not something start() discovers, and
    // a Delay_Resp is addressed to the whole port identity: setting it here
    // means the identity is comparable before any socket exists.
    selfPortId_.portNumber = config_.portNumber;
}

PTPSlave::~PTPSlave() {
    stop();
}

// ============================================================================
// Lifecycle
// ============================================================================

bool PTPSlave::start() {
    if (running_.load(std::memory_order_acquire)) {
        return false;
    }

    // Whoever starts this may try every few seconds until it can, so what is
    // wrong is said the first time only. A stream with no buffer drops it.
    std::ostream nowhere(nullptr);
    std::ostream& errorsOut = startFailed_ ? nowhere : std::cerr;

    PTPSlaveConfig starting = config_;
    starting.interfaceName = NetworkInterfaceDetection::ptpStartInterface(config_.interfaceName);
    interfaceName_ = starting.interfaceName;

    // Build our clock identity from the interface MAC
    uint8_t mac[6] = {0};
    if (getInterfaceMAC(mac)) {
        selfPortId_.clockIdentity = PTPClockIdentity::fromMAC(mac);
    } else {
        // Fallback: use random-ish identity
        errorsOut << "[PTPSlave] Warning: Could not get MAC for "
                  << interfaceName_ << ", using fallback identity" << '\n';
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int i = 0; i < 8; ++i) {
            selfPortId_.clockIdentity.id[i] = static_cast<uint8_t>((now >> (i * 8)) & 0xFF);
        }
    }
    selfPortId_.portNumber = config_.portNumber;

    // Create multicast sockets
    startFailed_ = !sockets_.open(starting, errorsOut);
    if (startFailed_) {
        errorsOut << "[PTPSlave] Failed to create PTP sockets on "
                  << interfaceName_ << '\n';
        return false;
    }

    // Reset state. The path delay goes whatever measured it: the interface may
    // be on another link by now.
    {
        std::lock_guard<std::mutex> lock(masterMutex_);
        foreignMasters_.clear();
        forgetParent();
    }
    resetPathDelay();
    counts_.resetForStart();

    running_.store(true, std::memory_order_release);

    std::cout << "[PTPSlave] Starting PTP slave on " << interfaceName_
              << " domain " << config_.domain
              << " (identity: " << selfPortId_.clockIdentity.toString() << ")"
              << '\n';

    // Start receive thread
    receiveThread_ = std::thread(&PTPSlave::receiveThread, this);

    // Start delay request thread
    delayReqThread_ = std::thread(&PTPSlave::delayReqThread, this);

    return true;
}

void PTPSlave::stop() {
    if (!running_.load(std::memory_order_acquire)) {
        return;
    }

    running_.store(false, std::memory_order_release);

    // Join first, close after. Closing here to unblock recv() was a data
    // race on the two descriptors of sockets_ -- plain ints written by this
    // thread while receiveThread() read them to build its fd_set
    // (ThreadSanitizer, TestPTPClock) -- and worse than a race in principle:
    // a descriptor closed while another thread is about to select() on it can
    // be reused by the kernel for something else before that thread notices.
    // Nothing needs the close to unblock anything: the receive loop polls
    // running_ on a 250 ms select timeout and the delay-request loop on a
    // 50 ms sleep, so the join costs a quarter of a second at most -- and it
    // cost that before too, since a closed socket wakes neither of them.
    if (receiveThread_.joinable()) {
        receiveThread_.join();
    }
    if (delayReqThread_.joinable()) {
        delayReqThread_.join();
    }

    sockets_.close();

    // Whoever holds the last measurement has to let go of it: this slave is
    // stopped whenever its host takes the segment as master, and the consumer
    // goes on reading, the getters as well as the callback.
    {
        std::lock_guard<std::mutex> lock(masterMutex_);
        foreignMasters_.clear();
        forgetParent();
    }
    reportMeasurement(false);

    std::cout << "[PTPSlave] Stopped. Stats: sync=" << counts_.sync.load()
              << " followUp=" << counts_.followUp.load()
              << " delayReq=" << counts_.delayReqSent.load()
              << " delayResp=" << counts_.delayResp.load()
              << " announce=" << counts_.announce.load()
              << " malformed=" << counts_.malformed.load()
              << '\n';
}

// ============================================================================
// Status Queries
// ============================================================================

std::string PTPSlave::getGrandmasterID() const {
    std::lock_guard<std::mutex> lock(masterMutex_);
    return currentMaster_ ? currentMaster_->grandmasterId().toString() : "";
}

uint8_t PTPSlave::getClockClass() const {
    std::lock_guard<std::mutex> lock(masterMutex_);
    return clockClassOf(currentMaster_);
}

uint8_t PTPSlave::getClockAccuracy() const {
    std::lock_guard<std::mutex> lock(masterMutex_);
    return clockAccuracyOf(currentMaster_);
}

void PTPSlave::setMeasurementCallback(PTPMeasurementCallback cb) {
    std::lock_guard<std::mutex> lock(callbackMutex_);
    measurementCallback_ = std::move(cb);
}

void PTPSlave::updateDiagnostics(PTPDiagnostics& diag) const {
    const PTPLockedOffset::Reading reading = offset_.read();
    diag.isLocked = reading.locked;
    diag.offsetNs = reading.offsetNs;
    diag.offsetStdDev = reading.deviationNs;
    diag.frequencyOffset = frequencyDriftPpb_.load(std::memory_order_acquire) / 1000.0; // PPB to PPM
    diag.currentDomain = config_.domain;

    diag.syncMessagesReceived = counts_.sync.load(std::memory_order_relaxed);
    diag.followUpMessagesReceived = counts_.followUp.load(std::memory_order_relaxed);
    diag.delayReqMessagesSent = counts_.delayReqSent.load(std::memory_order_relaxed);
    diag.delayRespMessagesReceived = counts_.delayResp.load(std::memory_order_relaxed);
    diag.announceMessagesReceived = counts_.announce.load(std::memory_order_relaxed);
    diag.domainMismatchErrors = counts_.domainMismatch.load(std::memory_order_relaxed);
    diag.malformedMessageErrors = counts_.malformed.load(std::memory_order_relaxed);

    std::lock_guard<std::mutex> lock(masterMutex_);
    diag.isConnected = currentMaster_.has_value();
    diag.masterClockID = currentMaster_ ? currentMaster_->grandmasterId().toString() : "";
    diag.clockClass = clockClassOf(currentMaster_);
    diag.clockAccuracy = clockAccuracyOf(currentMaster_);
}

// ============================================================================
// Receive Thread — handles Sync (event), Follow_Up (general), Announce
// ============================================================================

void PTPSlave::receiveThread() {
    const PTPSlaveSockets::Handler dispatch = [this](const uint8_t* data, size_t len,
                                                     uint64_t receiveTimeNs, bool onEventSocket) {
        dispatchMessage(data, len, receiveTimeNs, onEventSocket);
    };

    bool waitFailed = false;  // said once, not four times a second
    while (running_.load(std::memory_order_acquire)) {
        const PTPSlaveSockets::Wait wait = sockets_.receive(dispatch);
        if (wait == PTPSlaveSockets::Wait::Interrupted) continue;
        if (wait == PTPSlaveSockets::Wait::Failed) {
            // Not the end of this thread, which would leave a running slave
            // deaf: the kernel can be short of something for a moment.
            if (!waitFailed) {
                std::cerr << "[PTPSlave] Cannot wait for messages, trying again: "
                          << strerror(errno) << '\n';
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(250));
        }
        waitFailed = wait == PTPSlaveSockets::Wait::Failed;

        // Check for announce timeout (master lost) and for one of measurements
        const auto now = std::chrono::steady_clock::now();
        followBestMaster(now);
        expireStaleLock(now);
    }
}

// ============================================================================
// Delay Request Thread
// ============================================================================

void PTPSlave::delayReqThread() {
    while (running_.load(std::memory_order_acquire)) {
        // End to end needs a master to ask: the exchange is with it, and its
        // answer is meaningless before the first Sync, so sendDelayReq()
        // sends nothing until there is one. Peer delay does not --
        // it measures the link to the neighbour, which is a property of the
        // cable and is measured whether or not a grandmaster has been chosen
        // (IEEE 1588-2008 sec 11.4.1).
        if (config_.delayMechanism == DelayMechanism::PeerToPeer) {
            sendPdelayReq();
        } else {
            sendDelayReq();
        }

        // The advertised rate wins over the configured one once a
        // Delay_Resp has carried it; the configured value is what this slave
        // uses until then, and if the master advertises nothing usable. Asked
        // again on every turn of the wait: it is the parent's, and a new
        // parent must not wait out the interval of the last one.
        const auto intervalMs = [this] {
            const int advertised =
                config_.followAdvertisedIntervals
                    ? advertisedDelayReqIntervalMs_.load(std::memory_order_relaxed)
                    : 0;
            return std::chrono::milliseconds(advertised > 0 ? advertised
                                                            : config_.delayReqIntervalMs);
        };
        const auto waitStart = std::chrono::steady_clock::now();

        while (running_.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() - waitStart < intervalMs()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }
}


// Path delay, filtered the same way whichever mechanism measured it.
void PTPSlave::storeFilteredPathDelay(int64_t delayNs) {
    if (const std::optional<int64_t> delay = delayFilter_.add(delayNs)) {
        pathDelayNs_.store(*delay, std::memory_order_release);
    }
}

// ============================================================================
// Peer delay (IEEE 1588-2008 sec 11.4)
// ============================================================================

namespace {

// The header every peer-delay message shares. `length` is the message length
// the type carries.
void BuildPeerHeader(uint8_t* msg, PTPMessageType type, size_t length,
                     uint8_t domain, const PTPPortIdentity& source,
                     uint16_t sequenceId, bool twoStep) {
    std::memset(msg, 0, length);
    msg[0] = static_cast<uint8_t>(type);
    msg[1] = kPTPVersion;
    msg[2] = static_cast<uint8_t>((length >> 8) & 0xFF);
    msg[3] = static_cast<uint8_t>(length & 0xFF);
    msg[4] = domain;
    if (twoStep) msg[6] = 0x02;      // flagField octet 0, twoStepFlag
    for (int i = 0; i < 8; ++i) msg[20 + i] = source.clockIdentity.id[i];
    msg[28] = static_cast<uint8_t>((source.portNumber >> 8) & 0xFF);
    msg[29] = static_cast<uint8_t>(source.portNumber & 0xFF);
    msg[30] = static_cast<uint8_t>((sequenceId >> 8) & 0xFF);
    msg[31] = static_cast<uint8_t>(sequenceId & 0xFF);
    msg[32] = 5;                     // controlField: "all others", Table 23
    msg[33] = 0x7F;                  // logMessageInterval: none of them carries one, Table 24
}

void WriteTimestamp(uint8_t* msg, size_t offset, uint64_t nanoseconds) {
    const PTPTimestamp ts(nanoseconds);
    msg[offset]     = static_cast<uint8_t>((ts.secondsHi >> 8) & 0xFF);
    msg[offset + 1] = static_cast<uint8_t>(ts.secondsHi & 0xFF);
    msg[offset + 2] = static_cast<uint8_t>((ts.secondsLo >> 24) & 0xFF);
    msg[offset + 3] = static_cast<uint8_t>((ts.secondsLo >> 16) & 0xFF);
    msg[offset + 4] = static_cast<uint8_t>((ts.secondsLo >> 8) & 0xFF);
    msg[offset + 5] = static_cast<uint8_t>(ts.secondsLo & 0xFF);
    msg[offset + 6] = static_cast<uint8_t>((ts.nanoseconds >> 24) & 0xFF);
    msg[offset + 7] = static_cast<uint8_t>((ts.nanoseconds >> 16) & 0xFF);
    msg[offset + 8] = static_cast<uint8_t>((ts.nanoseconds >> 8) & 0xFF);
    msg[offset + 9] = static_cast<uint8_t>(ts.nanoseconds & 0xFF);
}

void WritePortIdentity(uint8_t* msg, size_t offset, const PTPPortIdentity& id) {
    for (int i = 0; i < 8; ++i) msg[offset + i] = id.clockIdentity.id[i];
    msg[offset + 8] = static_cast<uint8_t>((id.portNumber >> 8) & 0xFF);
    msg[offset + 9] = static_cast<uint8_t>(id.portNumber & 0xFF);
}

}  // namespace

PTPSlave::PdelayReqMessage PTPSlave::beginPdelayReq(const std::function<uint64_t()>& now) {
    PdelayReqMessage msg{};

    // The whole exchange is recorded in one step and before the request is on
    // the wire. The neighbour may answer before the send returns, and with only
    // the sequence recorded by then its answer was dropped, or measured with the
    // t1 of the request before.
    std::lock_guard<std::mutex> lock(pdelayMutex_);
    BuildPeerHeader(msg.data(), PTPMessageType::Pdelay_Req, msg.size(),
                    static_cast<uint8_t>(config_.domain), selfPortId_, 0, false);
    // originTimestamp is left zero: t1 is our own send time, and the responder
    // never reads the field (sec 11.4.2).

    // t1 is read in there, last: only the id is left to write.
    const uint16_t seqId = peerExchange_.request(now);
    msg[30] = static_cast<uint8_t>((seqId >> 8) & 0xFF);
    msg[31] = static_cast<uint8_t>(seqId & 0xFF);
    return msg;
}

bool PTPSlave::sendPdelayReq() {
    if (!sockets_.isOpen(PTPSlaveSockets::Channel::Event)) return false;

    // t1 is read in there, right before sending.
    const PdelayReqMessage msg = beginPdelayReq(&PTPSlaveSockets::systemTimeNs);
    if (!sockets_.send(PTPSlaveSockets::Channel::Event, PTPSlaveSockets::Group::PeerDelay,
                       msg.data(), msg.size())) {
        std::cerr << "[PTPSlave] Failed to send Pdelay_Req: " << strerror(errno)
                  << '\n';
        std::lock_guard<std::mutex> lock(pdelayMutex_);
        peerExchange_.dropRequest();
        return false;
    }

    counts_.pdelayReqSent.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// A peer-to-peer port that never answers leaves its neighbour unable to
// measure the link, so this end responds even though it is slave-only.
bool PTPSlave::sendPdelayResp(const PTPHeader& request, uint64_t receiptTimeNs) {
    if (!sockets_.isOpen(PTPSlaveSockets::Channel::Event) ||
        !sockets_.isOpen(PTPSlaveSockets::Channel::General)) return false;

    uint8_t resp[kMinPdelayRespSize];
    BuildPeerHeader(resp, PTPMessageType::Pdelay_Resp, sizeof(resp),
                    static_cast<uint8_t>(config_.domain), selfPortId_,
                    request.sequenceId, true);
    WriteTimestamp(resp, kTimestampOffset, receiptTimeNs);   // t2
    WritePortIdentity(resp, kRequestingPortOffset, request.sourcePortIdentity);

    if (!sockets_.send(PTPSlaveSockets::Channel::Event, PTPSlaveSockets::Group::PeerDelay,
                       resp, sizeof(resp))) {
        std::cerr << "[PTPSlave] Failed to send Pdelay_Resp: " << strerror(errno)
                  << '\n';
        return false;
    }

    // Two-step: the turnaround this end took is carried in the Follow_Up as
    // t3, so the requester can subtract it.
    const uint64_t t3 = PTPSlaveSockets::systemTimeNs();
    uint8_t followUp[kMinPdelayRespSize];
    BuildPeerHeader(followUp, PTPMessageType::Pdelay_Resp_FU, sizeof(followUp),
                    static_cast<uint8_t>(config_.domain), selfPortId_,
                    request.sequenceId, false);
    // The request's correctionField comes back (sec 11.4.3): it is what the
    // transparent clocks on its way here measured, and the requester has no
    // other way to learn it. In this one of the two answers only, because the
    // requester takes the sum of both.
    ptpWriteCorrectionField(followUp, request.correctionField);
    WriteTimestamp(followUp, kTimestampOffset, t3);
    WritePortIdentity(followUp, kRequestingPortOffset,
                      request.sourcePortIdentity);

    if (!sockets_.send(PTPSlaveSockets::Channel::General, PTPSlaveSockets::Group::PeerDelay,
                       followUp, sizeof(followUp))) {
        std::cerr << "[PTPSlave] Failed to send Pdelay_Resp_Follow_Up: "
                  << strerror(errno) << '\n';
        return false;
    }

    counts_.pdelayReqAnswered.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void PTPSlave::handlePdelayReq(const PTPHeader& header, uint64_t receiveTimeNs) {
    if (config_.delayMechanism != DelayMechanism::PeerToPeer) return;
    if (!config_.respondToPdelayReq) return;
    sendPdelayResp(header, receiveTimeNs);
}

void PTPSlave::handlePdelayResp(const PTPHeader& header, const uint8_t* data,
                                uint64_t receiveTimeNs) {
    if (config_.delayMechanism != DelayMechanism::PeerToPeer) return;

    PTPPortIdentity requestingPort;
    ptpParsePortIdentity(data, kRequestingPortOffset, requestingPort);
    if (!(requestingPort == selfPortId_)) return;      // answering someone else

    PTPTimestamp t2;
    if (!ptpParseTimestamp(data, kTimestampOffset, t2)) return;

    std::optional<PTPPeerAnswer> answer;
    {
        std::lock_guard<std::mutex> lock(pdelayMutex_);
        answer = peerExchange_.response(
            header.sequenceId, header.sourcePortIdentity,
            static_cast<int64_t>(t2.toNanoseconds()), static_cast<int64_t>(receiveTimeNs),
            header.correctionField, (header.flagField & kFlagTwoStep) != 0);
    }
    if (!answer) return;
    counts_.pdelayResp.fetch_add(1, std::memory_order_relaxed);
    if (answer->linkDelayNs) storeFilteredPathDelay(*answer->linkDelayNs);
}

void PTPSlave::handlePdelayRespFollowUp(const PTPHeader& header, const uint8_t* data) {
    if (config_.delayMechanism != DelayMechanism::PeerToPeer) return;

    PTPPortIdentity requestingPort;
    ptpParsePortIdentity(data, kRequestingPortOffset, requestingPort);
    if (!(requestingPort == selfPortId_)) return;

    PTPTimestamp t3;
    if (!ptpParseTimestamp(data, kTimestampOffset, t3)) return;

    std::optional<PTPPeerAnswer> answer;
    {
        std::lock_guard<std::mutex> lock(pdelayMutex_);
        answer = peerExchange_.followUp(header.sequenceId, header.sourcePortIdentity,
                                        static_cast<int64_t>(t3.toNanoseconds()),
                                        header.correctionField);
    }
    if (!answer) return;
    counts_.pdelayRespFollowUp.fetch_add(1, std::memory_order_relaxed);
    // The same filter and the same published path delay as the end-to-end
    // measurement: the offset arithmetic does not care which produced it.
    if (answer->linkDelayNs) storeFilteredPathDelay(*answer->linkDelayNs);
}

// ============================================================================
// Advertised Intervals
// ============================================================================

// IEEE 1588-2008 sec 7.7.2.1: logMessageInterval is log2 seconds, and 0x7F
// means the message is not being sent. Anything outside the configured bounds
// is refused rather than obeyed -- an advertised -12 would be 4096 Delay_Req a
// second at a master that probably meant something else.
int PTPSlave::logIntervalToMs(int8_t logInterval) const {
    if (logInterval == 0x7F) return 0;
    if (logInterval < config_.minLogInterval
        || logInterval > config_.maxLogInterval) {
        return 0;
    }
    // The arithmetic is the profiles package's, shared with the Teensy
    // firmware so the two never disagree by a millisecond again.
    return static_cast<int>(ptpLogIntervalToMilliseconds(logInterval));
}

// ============================================================================
// Message Handlers
// ============================================================================

void PTPSlave::dispatchMessage(const uint8_t* data, size_t len, uint64_t receiveTimeNs,
                               bool onEventSocket) {
    if (len < kPTPHeaderSize) return;

    PTPHeader header;
    if (!ptpParseHeader(data, len, header)) return;

    // Profile check: a gPTP master (majorSdoId 1) on this domain used to be
    // followed as if it were ours.
    if (config_.enforceMajorSdoId && header.getMajorSdoId() != config_.majorSdoId) {
        counts_.sdoIdMismatch.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    if (header.domainNumber != config_.domain) {
        counts_.domainMismatch.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    // A messageLength that is not this type's or not this datagram's, or a
    // timestamp with a billion nanoseconds or more (sec 13.3.2.4 and 5.3.3).
    // Past this the handlers read every field of their type without asking
    // for the length again.
    const PTPMessageCheck check = ptpCheckMessage(data, len);
    if (check == PTPMessageCheck::Malformed) {
        counts_.malformed.fetch_add(1, std::memory_order_relaxed);
    }
    if (check != PTPMessageCheck::Ok) return;

    // Our own request coming back through multicast loopback is not a peer,
    // and an Announce or a Sync of this port is no master to follow (sec
    // 9.3.2.5): the driver's master, which has this identity, sent it before
    // it gave the segment up. The port and not only the clock, because every
    // program of this machine takes its identity from the interface, and each
    // has a port number of its own: 1 is the driver's master and its slave
    // beside it, 2 its slave alone (PTPDInterface) and 3 that of aes67ptpd.
    if (header.sourcePortIdentity == selfPortId_) return;

    // Which socket a message is allowed on is IEEE 1588-2008 Table 15: event
    // messages carry a timestamp and belong on 319, general ones on 320.
    switch (header.getMessageType()) {
        case PTPMessageType::Sync:
            if (onEventSocket) handleSync(header, data, receiveTimeNs);
            break;
        case PTPMessageType::Pdelay_Req:
            if (onEventSocket) handlePdelayReq(header, receiveTimeNs);
            break;
        case PTPMessageType::Pdelay_Resp:
            if (onEventSocket) handlePdelayResp(header, data, receiveTimeNs);
            break;
        case PTPMessageType::Follow_Up:
            if (!onEventSocket) handleFollowUp(header, data);
            break;
        case PTPMessageType::Announce:
            if (!onEventSocket) handleAnnounce(header, data);
            break;
        case PTPMessageType::Pdelay_Resp_FU:
            if (!onEventSocket) handlePdelayRespFollowUp(header, data);
            break;
        case PTPMessageType::Delay_Resp:
            // A general message (Table 15, port 320), taken on either: it was
            // only handled on the event socket until 2026-08-31, so a
            // standards-compliant grandmaster's answer was silently dropped
            // and the slave could never measure path delay. Found by the PTP
            // loopback test: master sent 21 Delay_Resp, slave counted 0.
            handleDelayResp(header, data);
            break;
        default:
            break;
    }
}

void PTPSlave::deliverMessage(const uint8_t* data, size_t len, uint64_t receiveTimeNs,
                              bool onEventSocket) {
    dispatchMessage(data, len, receiveTimeNs, onEventSocket);
}

// IEEE 1588-2008 sec 9.5.4: a port synchronises to the port whose Announce the
// best master clock algorithm chose, and Sync, Follow_Up and Delay_Resp from
// any other are not used. Clock identity and port number both: two ports of
// one boundary clock are two different masters. With no master chosen yet
// there is no parent, and so nothing to synchronise to.
bool PTPSlave::isFromParent(const PTPPortIdentity& sender) const {
    std::lock_guard<std::mutex> lock(masterMutex_);
    return currentMaster_.has_value() && currentMaster_->sourcePort() == sender;
}

void PTPSlave::followBestMaster(std::chrono::steady_clock::time_point now) {
    bool lastOneGone = false;
    {
        std::lock_guard<std::mutex> lock(masterMutex_);
        const std::optional<PTPAnnounceData> best = foreignMasters_.best(now);

        // Another grandmaster behind the same parent counts too: the parent
        // relays another clock from then on.
        const bool sameOne = best && currentMaster_ &&
                             sameSource(best->dataset, currentMaster_->dataset) &&
                             best->grandmasterId() == currentMaster_->grandmasterId();
        lastOneGone = currentMaster_.has_value() && !sameOne;

        if (lastOneGone && !best) {
            // Silent, or announcing itself 255 steps away.
            std::cerr << "[PTPSlave] Master lost: no usable Announce for "
                      << std::chrono::duration_cast<std::chrono::milliseconds>(
                             now - currentMaster_->lastReceived).count()
                      << "ms" << '\n';
        }
        if (best && !sameOne) {
            std::cout << "[PTPSlave] " << (lastOneGone ? "Switching to" : "Accepted")
                      << " master: " << best->grandmasterId().toString()
                      << " class=" << static_cast<int>(best->dataset.clockClass)
                      << " accuracy=0x" << std::hex
                      << static_cast<int>(best->dataset.clockAccuracy) << std::dec << '\n';
        }

        if (lastOneGone) forgetParent();
        currentMaster_ = best;
    }
    if (lastOneGone) reportMeasurement(false);
}

// Everything below was measured against one master's clock and, for the
// end-to-end delay, over the way to that master. Averaging it with the next
// one's, or finishing its half-done exchange with the next one's answer,
// gives a number that belongs to neither.
//
// The request thread never looks at the parent, only at the last Sync: with that
// one gone, it asks nothing until the next parent has sent a whole Sync.
void PTPSlave::forgetParent() {
    currentMaster_.reset();
    {
        std::lock_guard<std::mutex> lock(exchangeMutex_);
        exchange_.forget();
    }
    advertisedDelayReqIntervalMs_.store(0, std::memory_order_relaxed);
    advertisedSyncIntervalMs_.store(0, std::memory_order_relaxed);
    offset_.clear();
    tracker_.reset();
    lastDriftTimeNs_ = 0;
    frequencyDriftPpb_.store(0.0, std::memory_order_release);
    // Peer delay is the exception: it is the link to the neighbour, whichever
    // master is behind it.
    if (config_.delayMechanism == DelayMechanism::EndToEnd) resetPathDelay();
}

int PTPSlave::getAdvertisedAnnounceIntervalMs() const {
    std::lock_guard<std::mutex> lock(masterMutex_);
    if (!currentMaster_ || !config_.followAdvertisedIntervals) return 0;
    return static_cast<int>(std::chrono::duration_cast<std::chrono::milliseconds>(
        announceIntervalOf(currentMaster_->logAnnounceInterval, config_.minLogInterval,
                           config_.maxLogInterval, std::chrono::nanoseconds::zero())).count());
}

// A master whose Syncs stop while its Announces go on leaves nothing to
// disagree with the line, so the lock is timed out as the Announces are: so
// many of the Sync intervals it announces, one second when it announces none a
// slave obeys, and never less than a second, which a busy host can hold a
// Sync up for.
void PTPSlave::expireStaleLock(std::chrono::steady_clock::time_point now) {
    if (!tracker_.locked()) return;
    const int advertised = advertisedSyncIntervalMs_.load(std::memory_order_relaxed);
    const std::chrono::milliseconds interval(advertised > 0 ? advertised : 1000);
    const auto timeout = std::max<std::chrono::milliseconds>(
        interval * config_.announceTimeoutMultiplier, std::chrono::seconds(1));
    if (now - lastMeasurement_ <= timeout) return;

    const PTPLockedOffset::Reading reading = offset_.read();
    tracker_.reset();
    offset_.publish({reading.offsetNs, reading.deviationNs, false, false});
    lastDriftTimeNs_ = 0;
    std::cout << "[PTPSlave] Lock LOST — no measurement for " << timeout.count() << "ms" << '\n';
    reportMeasurement(true);
}

void PTPSlave::resetPathDelay() {
    delayFilter_.clear();
    pathDelayNs_.store(0, std::memory_order_release);
}

namespace {

/// t1 of a one-step Sync or of a Follow_Up, or nothing when it is unusable.
std::optional<int64_t> originNsOf(const uint8_t* data) {
    PTPTimestamp origin;
    if (!ptpParseTimestamp(data, kTimestampOffset, origin) || origin.isZero()) return std::nullopt;
    return static_cast<int64_t>(origin.toNanoseconds());
}

}  // namespace

void PTPSlave::handleSync(const PTPHeader& header, const uint8_t* data,
                          uint64_t receiveTimeNs) {
    bool isTwoStep = (header.flagField & kFlagTwoStep) != 0;

    // AES67 grandmasters are two-step, and this slave is configured to
    // follow only those. The setting was read by nobody until now: a
    // one-step master was taken whatever `twoStepOnly` said, and the
    // one-step branch below did the arithmetic on the Sync's own origin
    // timestamp. Counted rather than dropped in silence, because a master
    // this slave refuses looks exactly like no master at all.
    if (config_.twoStepOnly && !isTwoStep) {
        counts_.oneStepRejected.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    if (!isFromParent(header.sourcePortIdentity)) return;

    counts_.sync.fetch_add(1, std::memory_order_relaxed);

    // Two-step: wait for Follow_Up with the precise t1.
    // One-step: origin timestamp in Sync IS t1.
    std::optional<PTPSyncTimes> complete;
    {
        std::lock_guard<std::mutex> lock(exchangeMutex_);
        advertisedSyncIntervalMs_.store(logIntervalToMs(header.logMessageInterval),
                                        std::memory_order_relaxed);
        complete = exchange_.sync(header.sequenceId, static_cast<int64_t>(receiveTimeNs),
                                  header.correctionField,
                                  isTwoStep, isTwoStep ? std::nullopt : originNsOf(data));
    }

    if (complete) calculateOffset(*complete);
}

void PTPSlave::handleFollowUp(const PTPHeader& header, const uint8_t* data) {
    if (!isFromParent(header.sourcePortIdentity)) return;

    counts_.followUp.fetch_add(1, std::memory_order_relaxed);

    std::optional<PTPSyncTimes> complete;
    {
        std::lock_guard<std::mutex> lock(exchangeMutex_);
        complete = exchange_.followUp(header.sequenceId, originNsOf(data), header.correctionField);
    }

    // Now we have t1 and t2 — compute offset (using existing path delay)
    if (complete) calculateOffset(*complete);
}

void PTPSlave::handleDelayResp(const PTPHeader& header, const uint8_t* data) {
    // Every master on the segment hears a multicast Delay_Req and may answer
    // it, with the same sequence and the same requester. Only the parent's
    // t4 is on the clock t1 came from.
    if (!isFromParent(header.sourcePortIdentity)) return;

    counts_.delayResp.fetch_add(1, std::memory_order_relaxed);

    // logMinDelayReqInterval: the rate this master wants Delay_Req at
    // (IEEE 1588-2008 sec 9.5.11.2). Recorded whatever the message turns out
    // to be for, so a Delay_Resp meant for another port still tells us the
    // rate the master is asking of everyone.
    if (config_.followAdvertisedIntervals) {
        const int advertised = logIntervalToMs(header.logMessageInterval);
        if (advertised > 0) {
            advertisedDelayReqIntervalMs_.store(advertised,
                                                std::memory_order_relaxed);
        }
    }

    // Verify the requesting port identity matches ours (bytes 44-53)
    PTPPortIdentity requestingPort;
    ptpParsePortIdentity(data, kRequestingPortOffset, requestingPort);
    if (!(requestingPort == selfPortId_)) return;

    // t4, the master's receive timestamp of our Delay_Req. The correctionField
    // is time the request spent inside transparent clocks, so it comes off the
    // path (IEEE 1588-2008 sec 11.3.2).
    PTPTimestamp received;
    if (!ptpParseTimestamp(data, kTimestampOffset, received)) return;
    std::optional<int64_t> t4Ns;
    if (!received.isZero()) {
        t4Ns = static_cast<int64_t>(received.toNanoseconds()) -
               ptpCorrectionToNanoseconds(header.correctionField);
    }

    std::optional<PTPDelayTimes> times;
    {
        std::lock_guard<std::mutex> lock(exchangeMutex_);
        times = exchange_.response(header.sequenceId, t4Ns);
    }

    // The delay is measured here and only here, once per answer, from this
    // exchange and the Sync before it (IEEE 1588-2008 sec 11.3.2). A later
    // Sync's t1 and t2 with this t3 and t4 would put half of any move of the
    // master into the delay. The rate is zero until three Syncs agree.
    if (times) storeFilteredPathDelay(times->meanPathDelayNs(tracker_.rate()));
}

void PTPSlave::handleAnnounce(const PTPHeader& header, const uint8_t* data) {
    counts_.announce.fetch_add(1, std::memory_order_relaxed);

    PTPAnnounceData announce = ptpParseAnnounce(header, data);
    announce.lastReceived = std::chrono::steady_clock::now();

    const std::chrono::nanoseconds configured =
        std::chrono::milliseconds(config_.announceIntervalMs);
    const std::chrono::nanoseconds interval =
        config_.followAdvertisedIntervals
            ? announceIntervalOf(announce.logAnnounceInterval, config_.minLogInterval,
                                 config_.maxLogInterval, configured)
            : configured;

    {
        std::lock_guard<std::mutex> lock(masterMutex_);
        foreignMasters_.record(announce, interval, config_.announceTimeoutMultiplier);
    }
    followBestMaster(announce.lastReceived);
}

// ============================================================================
// Delay Request Transmission
// ============================================================================

std::optional<PTPSlave::DelayReqMessage> PTPSlave::beginDelayReq(
    const std::function<uint64_t()>& now) {
    DelayReqMessage msg{};

    // Header
    msg[0] = static_cast<uint8_t>(PTPMessageType::Delay_Req); // transportSpecific=0 | messageType
    msg[1] = kPTPVersion;
    msg[2] = 0; // messageLength high byte
    msg[3] = 44; // messageLength low byte
    msg[4] = static_cast<uint8_t>(config_.domain);
    // flags = 0
    // correction = 0
    // reserved = 0

    // Source port identity (bytes 20-29)
    for (int i = 0; i < 8; ++i) {
        msg[20 + i] = selfPortId_.clockIdentity.id[i];
    }
    msg[28] = static_cast<uint8_t>((selfPortId_.portNumber >> 8) & 0xFF);
    msg[29] = static_cast<uint8_t>(selfPortId_.portNumber & 0xFF);

    // Control field = 1 for Delay_Req
    msg[32] = 1;

    // logMessageInterval = 0x7F (not applicable)
    msg[33] = 0x7F;

    // Origin timestamp (bytes 34-43) = 0 (we use t3 from our send time)

    // The whole exchange is recorded in one step and before the request is on
    // the wire: a reset falls before it, and there is no Sync to measure
    // with, or after it, and the answer is no longer waited for.
    std::lock_guard<std::mutex> lock(exchangeMutex_);

    // t3 is read in there, last: only the id is left to write.
    const std::optional<uint16_t> seqId = exchange_.request(now);
    if (!seqId) return std::nullopt;

    // Sequence ID (bytes 30-31)
    msg[30] = static_cast<uint8_t>((*seqId >> 8) & 0xFF);
    msg[31] = static_cast<uint8_t>(*seqId & 0xFF);
    return msg;
}

bool PTPSlave::sendDelayReq() {
    if (!sockets_.isOpen(PTPSlaveSockets::Channel::Event)) return false;

    // t3 is read in there, right before sending.
    const std::optional<DelayReqMessage> msg = beginDelayReq(&PTPSlaveSockets::systemTimeNs);
    if (!msg.has_value()) return false;

    if (!sockets_.send(PTPSlaveSockets::Channel::Event, PTPSlaveSockets::Group::Primary,
                       msg->data(), msg->size())) {
        std::cerr << "[PTPSlave] Failed to send Delay_Req: "
                  << strerror(errno) << '\n';
        std::lock_guard<std::mutex> lock(exchangeMutex_);
        exchange_.dropRequest();
        return false;
    }

    counts_.delayReqSent.fetch_add(1, std::memory_order_relaxed);
    return true;
}

// ============================================================================
// Offset Calculation
// ============================================================================

void PTPSlave::calculateOffset(const PTPSyncTimes& sync) {
    // What is filtered is t2 - t1, the offset with the path still in it: a
    // delay that is measured again moves the offset and not what the next
    // Sync is compared with. It always fits: both are below 2^63, see
    // ptpParseTimestamp.
    const PTPOffsetTracker::Outcome outcome = tracker_.add(sync.t2Ns, sync.t2Ns - sync.t1Ns);
    if (outcome == PTPOffsetTracker::Outcome::Restarted) startAgainAfterStep(sync.t2Ns);
    lastMeasurement_ = std::chrono::steady_clock::now();

    // offsetFromMaster = t2 - t1 - meanPathDelay (IEEE 1588-2008 sec 11.2),
    // with the delay the last exchanges measured: handleDelayResp() stores it
    // end to end, handlePdelayResp() and handlePdelayRespFollowUp() peer to peer. Zero until one has. Taking it
    // off fits in 64 bits as well: it is a second at most, and the times a
    // message may carry end six hundred million seconds before the bits do.
    const int64_t offset =
        tracker_.offsetNs() - pathDelayNs_.load(std::memory_order_acquire);
    const bool wasLocked = offset_.locked();
    const bool nowLocked = tracker_.locked();
    offset_.publish({offset, tracker_.deviationNs(), nowLocked, tracker_.inDoubt()});

    updateDrift(sync.t2Ns);

    if (nowLocked != wasLocked) {
        if (nowLocked) {
            std::cout << "[PTPSlave] LOCKED to master — offset="
                      << offset << "ns deviation="
                      << tracker_.deviationNs().value_or(0) << "ns delay="
                      << pathDelayNs_.load(std::memory_order_acquire) << "ns" << '\n';
        } else {
            std::cout << "[PTPSlave] Lock LOST — offset="
                      << offset << "ns" << '\n';
        }
    }

    reportMeasurement(true);
}

// One of the clocks was set. The parent is the same and so is the way to it,
// but an exchange with the step in the middle of it measures half the step as
// delay: the one in flight is dropped, and the history a small one may have
// got into starts over. The delay in use stays until the next is measured: it
// is the least of the last ones, so an exchange before the step gave it if
// there was one. If the only one there was had the step in it, it is wrong by
// half of it until then; past PTPPathDelayFilter::kMaxDelayNs that was never stored.
void PTPSlave::startAgainAfterStep(int64_t nowNs) {
    {
        std::lock_guard<std::mutex> lock(exchangeMutex_);
        exchange_.dropRequest();
    }
    delayFilter_.clear();
    // A step is no drift, and the crystals are the ones they were.
    if (lastDriftTimeNs_ != 0) lastDriftTimeNs_ = nowNs;
}

// The rate of the offset, looked at every half second of the slave's clock.
// Its own smoothing is for the figure that is shown; the filter has the rate of
// the last eight Syncs.
void PTPSlave::updateDrift(int64_t nowNs) {
    if (!tracker_.locked()) return;
    const double ppb = tracker_.rate() * 1e9;
    if (lastDriftTimeNs_ == 0) {
        frequencyDriftPpb_.store(ppb, std::memory_order_release);
    } else {
        if (nowNs - lastDriftTimeNs_ < 500000000LL) return;
        const double before = frequencyDriftPpb_.load(std::memory_order_acquire);
        frequencyDriftPpb_.store(before * 0.9 + ppb * 0.1, std::memory_order_release);
    }
    lastDriftTimeNs_ = nowNs;
}

// One mutex after the other, never the two together: the callback may ask this
// slave anything, and anything includes what masterMutex_ guards.
void PTPSlave::reportMeasurement(bool valid) {
    PTPMeasurement m;
    // From the thread that publishes the offset: nothing moves in between.
    const PTPLockedOffset::Reading reading = offset_.read();
    m.offsetFromMasterNs = reading.offsetNs;
    m.offsetDeviationNs = reading.deviationNs;
    m.locked = reading.locked;
    m.inDoubt = reading.inDoubt;
    m.meanPathDelayNs = pathDelayNs_.load(std::memory_order_acquire);
    m.frequencyDriftPpb = frequencyDriftPpb_.load(std::memory_order_acquire);
    {
        std::lock_guard<std::mutex> lock(masterMutex_);
        if (currentMaster_) m.grandmasterID = currentMaster_->grandmasterId();
        m.clockClass = clockClassOf(currentMaster_);
        m.clockAccuracy = clockAccuracyOf(currentMaster_);
    }
    m.valid = valid;

    std::lock_guard<std::mutex> lock(callbackMutex_);
    if (measurementCallback_) measurementCallback_(m);
}

// ============================================================================
// Utility
// ============================================================================

bool PTPSlave::getInterfaceMAC(uint8_t mac[6]) const {
    return copyInterfaceMAC(interfaceName_, mac);
}

} // namespace AES67
