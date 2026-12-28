//
// PTPMaster.cpp
// AES67 macOS Driver
//
// Wire format mirrors PTPSlave.cpp exactly (same header layout, same
// Announce field offsets) — a master built here must interoperate with any
// standard PTP slave, including this driver's own PTPSlave.
//

#include "PTPMaster.h"

#include "NetworkEngine/PTP/PTPIntervals.h"
#include "NetworkEngine/PTP/PTPPortNumbers.h"
#include "NetworkEngine/LinkLayerAddress.h"
#include "NetworkEngine/NetworkUtils.h"
#include "NetworkEngine/OwnMulticastOnly.h"
#include "NetworkEngine/SelectWait.h"

#include <algorithm>
#include "Driver/AudioThreadPriority.h"

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <ifaddrs.h>
#include <poll.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <iostream>

namespace AES67 {

namespace {
    constexpr const char* kPTPPrimaryMulticast = "224.0.1.129";
    // Ports come from PTPMasterConfig since 2026-08-31 (overridable for
    // the unprivileged loopback test); these header/size constants stay.
    constexpr uint8_t  kPTPVersion = 2;
    /// The default profile, which is what AES67 uses and this port serves.
    constexpr uint8_t  kMajorSdoId = 0;
    constexpr uint16_t kFlagTwoStep = 0x0200;
    constexpr size_t   kMaxPTPMessageSize = 1500;
    constexpr size_t   kHeaderSize = 34;
    constexpr int      kReceiveWaitMs = 250;  // how often running_ is looked at

    // Same offsets as PTPSlave.cpp's Announce parser, kept in sync by hand.
    // TestPTPLoopback has our slave follow the Announce built here, which
    // shows a gross mismatch only: no test compares the fields one by one.
    constexpr size_t kAnnounceGMPriority1Offset = 47;
    constexpr size_t kAnnounceGMClassOffset = 48;
    constexpr size_t kAnnounceGMAccuracyOffset = 49;
    constexpr size_t kAnnounceGMVarianceOffset = 50;
    constexpr size_t kAnnounceGMPriority2Offset = 52;
    constexpr size_t kAnnounceGMIdentityOffset = 53;
    constexpr size_t kAnnounceStepsRemovedOffset = 61;
    constexpr size_t kAnnounceTimeSourceOffset = 63;
    constexpr size_t kAnnounceMessageSize = 64;
    constexpr size_t kSyncMessageSize = 44;
    constexpr size_t kFollowUpMessageSize = 44;
    // Delay_Resp: header (34) + receiveTimestamp (10) + requestingPortIdentity
    // (10) — the exact layout PTPSlave::handleDelayResp parses.
    constexpr size_t kDelayRespMessageSize = 54;

    // How much longer than its listen window a port may wait for the second
    // Announce of a better clock. 3 s is what one heard at the very end needs
    // when it announces every 2 s, the default of IEEE 1588-2008 Annex J.3,
    // margin included. No more than that, counted from the end of the window
    // and not from each Announce: an Announce costs nothing to forge, and one
    // that claims 32 s, or a stream of new identities, must not leave the
    // segment without a master.
    constexpr auto kMaxExtraListening = std::chrono::seconds(3);
}

namespace {

double PeriodMs(std::chrono::nanoseconds period) {
    return std::chrono::duration<double, std::milli>(period).count();
}

/// The header at the start of a message, which has kHeaderSize octets at least.
PTPHeader HeaderOf(const uint8_t* message) {
    PTPHeader header{};
    header.transportAndType = message[0];
    header.versionPTP = message[1];
    header.messageLength = static_cast<uint16_t>((message[2] << 8) | message[3]);
    header.domainNumber = message[4];
    header.flagField = static_cast<uint16_t>((message[6] << 8) | message[7]);
    header.correctionField = ptpReadCorrectionField(message);
    std::copy_n(message + 20, 8, header.sourcePortIdentity.clockIdentity.id.begin());
    header.sourcePortIdentity.portNumber =
        static_cast<uint16_t>((message[28] << 8) | message[29]);
    header.sequenceId = static_cast<uint16_t>((message[30] << 8) | message[31]);
    header.controlField = message[32];
    header.logMessageInterval = static_cast<int8_t>(message[33]);
    return header;
}

}  // namespace

// ============================================================================
// Construction / destruction
// ============================================================================

// The wire byte and the period the transmit loop waits come from the same
// exponent, which is now what the configuration holds. While they were two
// numbers derived separately from a pair of millisecond ints, an interval
// that is not a power of two seconds made this port announce one rate and
// send another -- 100 ms announced as 125.
//
// There is no rounding left here: whoever chose the interval chose an
// exponent, and Shared PTPIntervals.h is where a millisecond figure becomes
// one, at the edge where a person typed it.
PTPMaster::PTPMaster(const PTPMasterConfig& config, PTPClockSource& clockSource)
    : config_(config),
      clockSource_(clockSource),
      logSyncInterval_(config.logSyncInterval),
      logAnnounceInterval_(config.logAnnounceInterval),
      syncPeriod_(logIntervalToNs(logSyncInterval_)),
      announcePeriod_(logIntervalToNs(logAnnounceInterval_)) {}

PTPMaster::~PTPMaster() { stop(); }

// ============================================================================
// Lifecycle
// ============================================================================

bool PTPMaster::start() {
    if (running_.load(std::memory_order_acquire)) return false;

    uint8_t mac[6] = {0};
    if (getInterfaceMAC(mac)) {
        selfPortId_.clockIdentity = PTPClockIdentity::fromMAC(mac);
    } else {
        std::cerr << "[PTPMaster] Warning: could not get MAC for "
                  << config_.interfaceName << ", using fallback identity" << '\n';
        auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        for (int i = 0; i < 8; ++i)
            selfPortId_.clockIdentity.id[i] = static_cast<uint8_t>((now >> (i * 8)) & 0xFF);
    }
    selfPortId_.portNumber = kMasterCapablePortNumber;
    grandmasterIdentity_ = selfPortId_.clockIdentity;

    if (!createSockets()) {
        std::cerr << "[PTPMaster] Failed to create PTP sockets on "
                  << config_.interfaceName << '\n';
        return false;
    }

    running_.store(true, std::memory_order_release);
    role_.store(PTPMasterRole::Listening, std::memory_order_release);
    startTime_ = std::chrono::steady_clock::now();

    receiveThread_ = std::thread(&PTPMaster::receiveThread, this);
    transmitThread_ = std::thread(&PTPMaster::transmitThread, this);

    return true;
}

void PTPMaster::stop() {
    if (!running_.load(std::memory_order_acquire)) return;
    running_.store(false, std::memory_order_release);

    if (receiveThread_.joinable()) receiveThread_.join();
    if (transmitThread_.joinable()) transmitThread_.join();

    closeSockets();
    // Who is on the segment now is not who will be on it at the next start:
    // the listen window is there to find out. Nor is it anybody's competitor
    // while this port is stopped.
    {
        std::lock_guard<std::mutex> lock(competitorMutex_);
        foreignMasters_.clear();
    }
    role_.store(PTPMasterRole::Listening, std::memory_order_release);
}

// ============================================================================
// Sockets — same setup as PTPSlave::createSockets(), both sides of the
// same multicast group and ports (IEEE 1588-2008 §13.1)
// ============================================================================

bool PTPMaster::createSockets() {
    eventSocket_ = socket(AF_INET, SOCK_DGRAM, 0);
    generalSocket_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (eventSocket_ < 0 || generalSocket_ < 0) {
        std::cerr << "[PTPMaster] Failed to create sockets: " << strerror(errno) << '\n';
        closeSockets();
        return false;
    }

    for (int sock : {eventSocket_, generalSocket_}) {
        int reuse = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
        setsockopt(sock, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));
        // The queue this master's Sync and Announce travel in. Unmarked
        // unless the configuration says otherwise.
        if (config_.dscp >= 0) {
            NetworkUtils::setQoSTrafficClass(sock, config_.dscp);
        }
    }

    // Bind BOTH sockets: general for foreign Announce (BMCA input), event
    // for inbound Delay_Req (2026-08-31 — unbound, the master could never
    // hear a slave's Delay_Req, so no slave could measure path delay).
    struct sockaddr_in genAddr{};
    genAddr.sin_family = AF_INET;
    genAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    genAddr.sin_port = htons(config_.generalPort);
    if (bind(generalSocket_, reinterpret_cast<struct sockaddr*>(&genAddr), sizeof(genAddr)) < 0) {
        std::cerr << "[PTPMaster] Failed to bind general socket: " << strerror(errno) << '\n';
        closeSockets();
        return false;
    }
    struct sockaddr_in evtAddr{};
    evtAddr.sin_family = AF_INET;
    evtAddr.sin_addr.s_addr = htonl(INADDR_ANY);
    evtAddr.sin_port = htons(config_.eventPort);
    if (bind(eventSocket_, reinterpret_cast<struct sockaddr*>(&evtAddr), sizeof(evtAddr)) < 0) {
        std::cerr << "[PTPMaster] Failed to bind event socket: " << strerror(errno) << '\n';
        closeSockets();
        return false;
    }

    // Resolve the configured interface's IP for the multicast join/send-if.
    struct ip_mreq mreq{};
    mreq.imr_multiaddr.s_addr = inet_addr(kPTPPrimaryMulticast);
    struct ifaddrs* ifaddrs_ptr = nullptr;
    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (struct ifaddrs* ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_addr && ifa->ifa_addr->sa_family == AF_INET &&
                config_.interfaceName == ifa->ifa_name) {
                mreq.imr_interface = reinterpret_cast<struct sockaddr_in*>(ifa->ifa_addr)->sin_addr;
                break;
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }

    for (int sock : {generalSocket_, eventSocket_}) {
        hearOwnMulticastOnly(sock);
        if (setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
            std::cerr << "[PTPMaster] Failed to join multicast: "
                      << strerror(errno) << '\n';
            closeSockets();
            return false;
        }
    }

    unsigned char ttl = 1; // Same-segment only — no PTP boundary clock routing here.
    for (int sock : {eventSocket_, generalSocket_}) {
        setsockopt(sock, IPPROTO_IP, IP_MULTICAST_IF, &mreq.imr_interface, sizeof(mreq.imr_interface));
        setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    }

    return true;
}

void PTPMaster::closeSockets() {
    if (eventSocket_ >= 0) { close(eventSocket_); eventSocket_ = -1; }
    if (generalSocket_ >= 0) { close(generalSocket_); generalSocket_ = -1; }
}

bool PTPMaster::getInterfaceMAC(uint8_t mac[6]) const {
    return copyInterfaceMAC(config_.interfaceName, mac);
}

// ============================================================================
// BMCA
// ============================================================================

PTPAnnounceData PTPMaster::ourAnnounceData() const {
    PTPAnnounceData data{};
    data.setSourcePort(selfPortId_);
    data.setGrandmasterId(grandmasterIdentity_);
    data.dataset.clockClass = clockSource_.clockClass();
    data.dataset.clockAccuracy = static_cast<uint8_t>(clockSource_.clockAccuracy());
    data.dataset.offsetScaledLogVariance = 0xFFFF; // unknown/worst — honest default, no variance estimator yet
    data.dataset.priority1 = config_.priority1;
    data.dataset.priority2 = config_.priority2;
    data.dataset.stepsRemoved = 0; // we are the grandmaster, not relaying
    data.timeSource = 0xA0; // INTERNAL_OSCILLATOR, §7.6.2.6 Table 7 — true for both clock sources today
    data.logAnnounceInterval = logAnnounceInterval_;
    return data;
}

std::optional<PTPAnnounceData> PTPMaster::currentCompetitor() const {
    std::lock_guard<std::mutex> lock(competitorMutex_);
    return foreignMasters_.best(std::chrono::steady_clock::now());
}

void PTPMaster::evaluateBMCA() {
    // A clock that can't legally be a grandmaster (see PTPBMCA.h) never
    // transmits, full stop — no amount of network silence changes that.
    if (clockSource_.clockClass() == PTP_CLOCK_CLASS_SLAVE_ONLY) {
        role_.store(PTPMasterRole::Passive, std::memory_order_release);
        return;
    }

    // A tie goes to us: isBetterMaster is strict, so a competitor that is not
    // strictly better leaves this port announcing, exactly as before.
    const PTPAnnounceData ours = ourAnnounceData();
    const std::optional<PTPAnnounceData> competitor = currentCompetitor();
    if (competitor.has_value() && isBetterMaster(competitor->dataset, ours.dataset)) {
        role_.store(PTPMasterRole::Passive, std::memory_order_release);
        return;
    }

    if (role_.load(std::memory_order_acquire) == PTPMasterRole::Listening) {
        const auto now = std::chrono::steady_clock::now();
        const auto listenWindow =
            announcePeriod_ * config_.announceReceiptTimeoutMultiplier;
        // Nobody else heard yet: wait the initial listen window out.
        if (!competitor.has_value() && now - startTime_ < listenWindow) return;
        // Somebody better heard once: going Master now would mean taking it
        // back at its second Announce, with every slave made to follow twice.
        if (now - startTime_ < listenWindow + kMaxExtraListening && expectsBetter(ours, now)) {
            return;
        }
    }
    role_.store(PTPMasterRole::Master, std::memory_order_release);
}

bool PTPMaster::expectsBetter(const PTPAnnounceData& ours,
                              std::chrono::steady_clock::time_point now) const {
    std::lock_guard<std::mutex> lock(competitorMutex_);
    return foreignMasters_.expectsBetterThan(ours.dataset, now);
}

void PTPMaster::handleForeignAnnounce(const PTPHeader& header, const uint8_t* data) {
    PTPAnnounceData announce{};
    announce.setSourcePort(header.sourcePortIdentity);
    announce.dataset.priority1 = data[kAnnounceGMPriority1Offset];
    announce.dataset.clockClass = data[kAnnounceGMClassOffset];
    announce.dataset.clockAccuracy = data[kAnnounceGMAccuracyOffset];
    announce.dataset.offsetScaledLogVariance =
        static_cast<uint16_t>((data[kAnnounceGMVarianceOffset] << 8) | data[kAnnounceGMVarianceOffset + 1]);
    announce.dataset.priority2 = data[kAnnounceGMPriority2Offset];
    for (size_t i = 0; i < 8; ++i)
        announce.dataset.grandmasterIdentity[i] = data[kAnnounceGMIdentityOffset + i];
    announce.dataset.stepsRemoved =
        static_cast<uint16_t>((data[kAnnounceStepsRemovedOffset] << 8) | data[kAnnounceStepsRemovedOffset + 1]);
    announce.timeSource = data[kAnnounceTimeSourceOffset];
    announce.logAnnounceInterval = header.logMessageInterval;
    announce.lastReceived = std::chrono::steady_clock::now();

    // Hearing our own Announce looped back (multicast on the same host, or
    // a switch that reflects it) isn't a competitor.
    if (announce.grandmasterId() == grandmasterIdentity_) return;

    foreignAnnounceCount_.fetch_add(1, std::memory_order_relaxed);

    std::lock_guard<std::mutex> lock(competitorMutex_);
    // Every one of them, not only the best: when the best leaves, whether
    // this port may transmit depends on who else is still there.
    foreignMasters_.record(announce,
                           announceIntervalOf(announce.logAnnounceInterval,
                                              kPtpMinUsableLogInterval, kPtpMaxUsableLogInterval,
                                              announcePeriod_),
                           config_.announceReceiptTimeoutMultiplier);
}

// ============================================================================
// Threads
// ============================================================================

void PTPMaster::receiveThread() {
    AudioThreadPriority::configureForRealTime(PeriodMs(announcePeriod_));

    uint8_t buf[kMaxPTPMessageSize];
    bool waitFailed = false;  // said once, not four times a second
    while (running_.load(std::memory_order_acquire)) {
        // Both sockets, one thread: general carries foreign Announce (BMCA
        // input), event carries inbound Delay_Req. Only the one with something
        // to read is read, and as long as it has more the wait is no wait.
        // Taking them in turn, with a read that blocks, ties the two together:
        // another master sends 8 Sync against 8 Follow_Up and an Announce, so
        // the general queue grew by a message a second and an Announce came
        // out of it, minutes later, as one just heard.
        struct pollfd sockets[] = {{generalSocket_, POLLIN, 0}, {eventSocket_, POLLIN, 0}};
        const SelectOutcome outcome = waitReadable(sockets, 2, kReceiveWaitMs);
        if (outcome == SelectOutcome::Failed) {
            // Not the end of this thread: the other one goes on sending, and a
            // master that does not listen never gives way to a better clock.
            if (!waitFailed) {
                std::cerr << "[PTPMaster] Cannot wait for messages, trying again: "
                          << strerror(errno) << '\n';
            }
            waitFailed = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(kReceiveWaitMs));
            continue;
        }
        waitFailed = false;
        if (outcome != SelectOutcome::Ready) continue; // the loop re-checks running_

        for (const struct pollfd& socket : sockets) {
            if (socket.revents == 0) continue;
            ssize_t received = recv(socket.fd, buf, sizeof(buf), MSG_DONTWAIT);
            if (received <= 0) continue;

            // Another domain's messages are not ours to judge, and with no
            // whole header there is no domain to go by.
            const auto length = static_cast<size_t>(received);
            if (length < kHeaderSize) continue;
            const PTPHeader header = HeaderOf(buf);
            if (header.domainNumber != static_cast<uint8_t>(config_.domain)) continue;
            // Nor are another profile's.
            if (!ptpIsForMasterOf(kMajorSdoId, header.getMessageType(), header.getMajorSdoId())) {
                continue;
            }

            // Too short for its type, a messageLength that is not this
            // datagram's, or a timestamp with a billion nanoseconds or more:
            // dropped before anything else is read out of it.
            const PTPMessageCheck check = ptpCheckMessage(buf, length);
            if (check == PTPMessageCheck::Malformed) {
                malformedCount_.fetch_add(1, std::memory_order_relaxed);
            }
            if (check != PTPMessageCheck::Ok) continue;
            // t4 for a Delay_Req: sampled as close to reception as we get.
            const uint64_t receiptNs = clockSource_.currentTimeNs();

            if (header.getMessageType() == PTPMessageType::Announce) {
                handleForeignAnnounce(header, buf);
            } else if (header.getMessageType() == PTPMessageType::Delay_Req) {
                if (role_.load(std::memory_order_acquire) == PTPMasterRole::Master) {
                    handleDelayReq(header, header.sequenceId, receiptNs);
                }
            }
        }
    }
}

void PTPMaster::transmitThread() {
    AudioThreadPriority::configureForRealTime(PeriodMs(syncPeriod_));

    // Deadlines, not stamps of when something last happened. Restamping from
    // the moment of the send and then sleeping a fixed tick rounds every
    // period up to the next tick and never gives the slack back, so the rate
    // drifts slow and stays slow: at a 125 ms Sync interval and a 10 ms tick
    // an outside observer (Eines' aoip-stress ptp, 2026-09-16) measured a mean
    // of 131.9 ms -- 5.5% slower than the logSyncInterval this master
    // announces, which is the number every slave sizes its timeouts from.
    constexpr auto kBMCAPeriod = std::chrono::milliseconds(200);
    // How long the loop may sleep in one go, so that stop() is still noticed
    // promptly. It bounds the wait, not the period.
    constexpr auto kMaxSleep = std::chrono::milliseconds(10);

    auto nextAnnounce = std::chrono::steady_clock::now();
    auto nextSync = std::chrono::steady_clock::now() + syncPeriod_;
    auto nextBMCATick = std::chrono::steady_clock::now();

    // Advances a deadline by its period, and resynchronises it to now when the
    // thread was held off for longer than one period: a deadline left in the
    // past would otherwise be met by a burst of catch-up messages, which is
    // worse for a slave than the interval it missed.
    const auto advance = [](std::chrono::steady_clock::time_point& deadline,
                            std::chrono::steady_clock::duration period,
                            std::chrono::steady_clock::time_point now) {
        deadline += period;
        if (deadline <= now) deadline = now + period;
    };

    while (running_.load(std::memory_order_acquire)) {
        const auto now = std::chrono::steady_clock::now();

        if (now >= nextBMCATick) {
            evaluateBMCA();
            advance(nextBMCATick, kBMCAPeriod, now);
        }

        if (role_.load(std::memory_order_acquire) == PTPMasterRole::Master) {
            if (now >= nextAnnounce) {
                sendAnnounce();
                advance(nextAnnounce, announcePeriod_, now);
            }
            if (now >= nextSync) {
                sendSyncAndFollowUp();
                advance(nextSync, syncPeriod_, now);
            }
        } else {
            // Not sending: keep the deadlines from falling behind, so taking
            // the role back does not start with a burst.
            if (now >= nextAnnounce) advance(nextAnnounce, announcePeriod_, now);
            if (now >= nextSync) advance(nextSync, syncPeriod_, now);
        }

        // Sleep to the earliest deadline rather than a fixed tick, so a period
        // is not quantised to the tick either.
        auto wakeAt = std::min({nextAnnounce, nextSync, nextBMCATick});
        const auto ceiling = std::chrono::steady_clock::now() + kMaxSleep;
        if (wakeAt > ceiling) wakeAt = ceiling;
        std::this_thread::sleep_until(wakeAt);
    }
}

// ============================================================================
// Message construction — mirrors PTPSlave.cpp's Delay_Req builder
// ============================================================================

bool PTPMaster::sendAnnounce() {
    if (generalSocket_ < 0) return false;

    uint8_t msg[kAnnounceMessageSize];
    std::memset(msg, 0, sizeof(msg));

    const uint16_t seqId = announceSequenceId_++;
    const PTPAnnounceData data = ourAnnounceData();

    msg[0] = static_cast<uint8_t>(PTPMessageType::Announce);
    msg[1] = kPTPVersion;
    msg[2] = 0; msg[3] = static_cast<uint8_t>(kAnnounceMessageSize);
    msg[4] = static_cast<uint8_t>(config_.domain);
    // flags = 0, correction = 0, reserved = 0

    for (int i = 0; i < 8; ++i) msg[20 + i] = selfPortId_.clockIdentity.id[i];
    msg[28] = static_cast<uint8_t>((selfPortId_.portNumber >> 8) & 0xFF);
    msg[29] = static_cast<uint8_t>(selfPortId_.portNumber & 0xFF);
    msg[30] = static_cast<uint8_t>((seqId >> 8) & 0xFF);
    msg[31] = static_cast<uint8_t>(seqId & 0xFF);
    msg[32] = 5; // controlField: Announce, IEEE 1588-2008 Table 23
    msg[33] = static_cast<uint8_t>(logAnnounceInterval_);

    // originTimestamp (34-43) and currentUtcOffset (44-45) left zero, and so
    // are the flags ptpTimescale and currentUtcOffsetValid: the time sent here
    // is this machine's, which is UTC and not TAI, and no offset is claimed.
    msg[46] = 0; // reserved

    msg[kAnnounceGMPriority1Offset] = data.dataset.priority1;
    msg[kAnnounceGMClassOffset] = data.dataset.clockClass;
    msg[kAnnounceGMAccuracyOffset] = data.dataset.clockAccuracy;
    msg[kAnnounceGMVarianceOffset] = static_cast<uint8_t>((data.dataset.offsetScaledLogVariance >> 8) & 0xFF);
    msg[kAnnounceGMVarianceOffset + 1] = static_cast<uint8_t>(data.dataset.offsetScaledLogVariance & 0xFF);
    msg[kAnnounceGMPriority2Offset] = data.dataset.priority2;
    for (int i = 0; i < 8; ++i) msg[kAnnounceGMIdentityOffset + i] = data.dataset.grandmasterIdentity[i];
    msg[kAnnounceStepsRemovedOffset] = static_cast<uint8_t>((data.dataset.stepsRemoved >> 8) & 0xFF);
    msg[kAnnounceStepsRemovedOffset + 1] = static_cast<uint8_t>(data.dataset.stepsRemoved & 0xFF);
    msg[kAnnounceTimeSourceOffset] = data.timeSource;

    struct sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_addr.s_addr = inet_addr(kPTPPrimaryMulticast);
    dest.sin_port = htons(config_.generalPort);

    ssize_t sent = sendto(generalSocket_, msg, sizeof(msg), 0,
                          reinterpret_cast<struct sockaddr*>(&dest), sizeof(dest));
    if (sent < 0) {
        std::cerr << "[PTPMaster] Failed to send Announce: " << strerror(errno) << '\n';
        return false;
    }
    announceSentCount_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

bool PTPMaster::sendSyncAndFollowUp() {
    if (eventSocket_ < 0 || generalSocket_ < 0) return false;

    const uint16_t seqId = syncSequenceId_++;

    struct sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_addr.s_addr = inet_addr(kPTPPrimaryMulticast);

    // --- Sync (two-step: origin timestamp is zero here, real time goes in
    //     Follow_Up — AES67-2018 requires two-step clocks, PTPSlave.h) ---
    uint8_t sync[kSyncMessageSize];
    std::memset(sync, 0, sizeof(sync));
    sync[0] = static_cast<uint8_t>(PTPMessageType::Sync);
    sync[1] = kPTPVersion;
    sync[2] = 0; sync[3] = static_cast<uint8_t>(kSyncMessageSize);
    sync[4] = static_cast<uint8_t>(config_.domain);
    sync[6] = static_cast<uint8_t>((kFlagTwoStep >> 8) & 0xFF);
    sync[7] = static_cast<uint8_t>(kFlagTwoStep & 0xFF);
    for (int i = 0; i < 8; ++i) sync[20 + i] = selfPortId_.clockIdentity.id[i];
    sync[28] = static_cast<uint8_t>((selfPortId_.portNumber >> 8) & 0xFF);
    sync[29] = static_cast<uint8_t>(selfPortId_.portNumber & 0xFF);
    sync[30] = static_cast<uint8_t>((seqId >> 8) & 0xFF);
    sync[31] = static_cast<uint8_t>(seqId & 0xFF);
    sync[32] = 0; // controlField: Sync
    // Sync's own interval, not Announce's.
    sync[33] = static_cast<uint8_t>(logSyncInterval_);

    // t1: our clock, sampled as close to the send() call as practical.
    const uint64_t t1 = clockSource_.currentTimeNs();

    dest.sin_port = htons(config_.eventPort);
    if (sendto(eventSocket_, sync, sizeof(sync), 0,
               reinterpret_cast<struct sockaddr*>(&dest), sizeof(dest)) < 0) {
        std::cerr << "[PTPMaster] Failed to send Sync: " << strerror(errno) << '\n';
        return false;
    }

    // --- Follow_Up: carries the precise t1 ---
    uint8_t followUp[kFollowUpMessageSize];
    std::memset(followUp, 0, sizeof(followUp));
    followUp[0] = static_cast<uint8_t>(PTPMessageType::Follow_Up);
    followUp[1] = kPTPVersion;
    followUp[2] = 0; followUp[3] = static_cast<uint8_t>(kFollowUpMessageSize);
    followUp[4] = static_cast<uint8_t>(config_.domain);
    for (int i = 0; i < 8; ++i) followUp[20 + i] = selfPortId_.clockIdentity.id[i];
    followUp[28] = static_cast<uint8_t>((selfPortId_.portNumber >> 8) & 0xFF);
    followUp[29] = static_cast<uint8_t>(selfPortId_.portNumber & 0xFF);
    followUp[30] = static_cast<uint8_t>((seqId >> 8) & 0xFF); // same sequenceId as the Sync it follows
    followUp[31] = static_cast<uint8_t>(seqId & 0xFF);
    followUp[32] = 2; // controlField: Follow_Up
    followUp[33] = static_cast<uint8_t>(logSyncInterval_); // the Sync's, sec 13.3.2.11 Table 24

    const PTPTimestamp t1ts(t1);
    followUp[34] = static_cast<uint8_t>((t1ts.secondsHi >> 8) & 0xFF);
    followUp[35] = static_cast<uint8_t>(t1ts.secondsHi & 0xFF);
    followUp[36] = static_cast<uint8_t>((t1ts.secondsLo >> 24) & 0xFF);
    followUp[37] = static_cast<uint8_t>((t1ts.secondsLo >> 16) & 0xFF);
    followUp[38] = static_cast<uint8_t>((t1ts.secondsLo >> 8) & 0xFF);
    followUp[39] = static_cast<uint8_t>(t1ts.secondsLo & 0xFF);
    followUp[40] = static_cast<uint8_t>((t1ts.nanoseconds >> 24) & 0xFF);
    followUp[41] = static_cast<uint8_t>((t1ts.nanoseconds >> 16) & 0xFF);
    followUp[42] = static_cast<uint8_t>((t1ts.nanoseconds >> 8) & 0xFF);
    followUp[43] = static_cast<uint8_t>(t1ts.nanoseconds & 0xFF);

    dest.sin_port = htons(config_.generalPort);
    if (sendto(generalSocket_, followUp, sizeof(followUp), 0,
               reinterpret_cast<struct sockaddr*>(&dest), sizeof(dest)) < 0) {
        std::cerr << "[PTPMaster] Failed to send Follow_Up: " << strerror(errno) << '\n';
        return false;
    }

    syncSentCount_.fetch_add(1, std::memory_order_relaxed);
    return true;
}

void PTPMaster::handleDelayReq(const PTPHeader& header, uint16_t sequenceId, uint64_t t4Ns) {
    if (generalSocket_ < 0) return;

    uint8_t msg[kDelayRespMessageSize];
    std::memset(msg, 0, sizeof(msg));

    msg[0] = static_cast<uint8_t>(PTPMessageType::Delay_Resp);
    msg[1] = kPTPVersion;
    msg[2] = 0; msg[3] = static_cast<uint8_t>(kDelayRespMessageSize);
    msg[4] = static_cast<uint8_t>(config_.domain);
    // The request's correctionField goes back in the answer (IEEE 1588-2008
    // sec 11.3.2): it holds the residence time the transparent clocks added
    // on the way here, and the slave has nowhere else to learn it from.
    ptpWriteCorrectionField(msg, header.correctionField);
    for (int i = 0; i < 8; ++i) msg[20 + i] = selfPortId_.clockIdentity.id[i];
    msg[28] = static_cast<uint8_t>((selfPortId_.portNumber >> 8) & 0xFF);
    msg[29] = static_cast<uint8_t>(selfPortId_.portNumber & 0xFF);
    // sequenceId echoes the Delay_Req's — that is how the slave matches
    // the answer to its own request (PTPSlave::handleDelayResp).
    msg[30] = static_cast<uint8_t>((sequenceId >> 8) & 0xFF);
    msg[31] = static_cast<uint8_t>(sequenceId & 0xFF);
    msg[32] = 3; // controlField: Delay_Resp, IEEE 1588-2008 Table 23
    // logMinDelayReqInterval: the rate this master asks Delay_Req at.
    msg[33] = static_cast<uint8_t>(config_.logMinDelayReqInterval);

    // receiveTimestamp: t4, when the Delay_Req reached us.
    const PTPTimestamp t4ts(t4Ns);
    msg[34] = static_cast<uint8_t>((t4ts.secondsHi >> 8) & 0xFF);
    msg[35] = static_cast<uint8_t>(t4ts.secondsHi & 0xFF);
    msg[36] = static_cast<uint8_t>((t4ts.secondsLo >> 24) & 0xFF);
    msg[37] = static_cast<uint8_t>((t4ts.secondsLo >> 16) & 0xFF);
    msg[38] = static_cast<uint8_t>((t4ts.secondsLo >> 8) & 0xFF);
    msg[39] = static_cast<uint8_t>(t4ts.secondsLo & 0xFF);
    msg[40] = static_cast<uint8_t>((t4ts.nanoseconds >> 24) & 0xFF);
    msg[41] = static_cast<uint8_t>((t4ts.nanoseconds >> 16) & 0xFF);
    msg[42] = static_cast<uint8_t>((t4ts.nanoseconds >> 8) & 0xFF);
    msg[43] = static_cast<uint8_t>(t4ts.nanoseconds & 0xFF);

    // requestingPortIdentity: the slave's own identity, copied from the
    // request — the slave rejects a Delay_Resp naming anyone else.
    for (int i = 0; i < 8; ++i) msg[44 + i] = header.sourcePortIdentity.clockIdentity.id[i];
    msg[52] = static_cast<uint8_t>((header.sourcePortIdentity.portNumber >> 8) & 0xFF);
    msg[53] = static_cast<uint8_t>(header.sourcePortIdentity.portNumber & 0xFF);

    struct sockaddr_in dest{};
    dest.sin_family = AF_INET;
    dest.sin_addr.s_addr = inet_addr(kPTPPrimaryMulticast);
    dest.sin_port = htons(config_.generalPort);

    if (sendto(generalSocket_, msg, sizeof(msg), 0,
               reinterpret_cast<struct sockaddr*>(&dest), sizeof(dest)) < 0) {
        std::cerr << "[PTPMaster] Failed to send Delay_Resp: " << strerror(errno) << '\n';
        return;
    }
    delayRespSentCount_.fetch_add(1, std::memory_order_relaxed);
}

} // namespace AES67
