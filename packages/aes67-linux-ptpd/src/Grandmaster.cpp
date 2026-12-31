#include "Grandmaster.h"

#include "NetworkEngine/PTP/PTPIntervals.h"

#include <algorithm>
#include <cstdio>

namespace AES67::LinuxPtpd {
namespace {

using Clock = std::chrono::steady_clock;

// What to announce, and what it means. The box that does this against a word
// clock announces the same two, for the same reason: a reference that gives
// frequency and an edge per second carries no traceable absolute time, so
// clockClass 6 -- locked to a primary reference such as GPS -- would be a
// lie. 13 is synchronised to an application-specific source, which is what
// this is.
constexpr uint8_t kClockClassLocked = 13;
constexpr uint8_t kClockClassFree = 248;
constexpr uint8_t kTimeSourceLocked = 0x90;  // OTHER
constexpr uint8_t kTimeSourceFree = 0xA0;    // INTERNAL_OSCILLATOR

constexpr std::chrono::milliseconds kLinkCheckPeriod{100};

/// announceReceiptTimeout, in announce intervals (sec 7.7.3.1): how long a
/// master may be silent, and how long to listen before being one.
constexpr int kAnnounceReceiptTimeout = 3;

/// How much longer to listen when a better master has been heard once and its
/// second Announce is due: starting now would make every slave follow twice.
constexpr std::chrono::seconds kMaxExtraListening{3};

/// Syncs in a row that did not go out, or whose transmit timestamp did not
/// come, at which a master stops being one. Slaves cannot follow it, and while
/// it announces no other master takes its place. Some lost ones say nothing;
/// ten without a stamp are two seconds, of --tx-timeout-ms each, ten that do
/// not go out about one, and either about nine with one Sync a second.
constexpr int kLostSyncsToStop = 10;

/// How long it then gives way to a worse master before it tries again: whether
/// its Syncs are of use again it can only see by sending. Every try that fails costs
/// the slaves a change of master and back, so the wait doubles each time it had
/// another one to give way to.
constexpr std::chrono::minutes kFirstRetryWait{1};
constexpr std::chrono::minutes kLongestRetryWait{60};

/// The next deadline of something that happens every `period`. A machine that
/// was stopped (a suspend, a long stall) would otherwise send a burst catching
/// up on every message it missed.
void advance(Clock::time_point& deadline, std::chrono::nanoseconds period, Clock::time_point now) {
    deadline += period;
    if (deadline < now) deadline = now + period;
}

/// A stamp as it would have been at the wire (IEEE 1588-2008 sec 7.3.4.2): the
/// egress latency is added to when a message left, the ingress latency taken
/// from when one arrived.
uint64_t moved(uint64_t stampNs, int64_t byNs) {
    return stampNs + static_cast<uint64_t>(byNs);
}

unsigned long long printable(uint64_t count) { return static_cast<unsigned long long>(count); }

}  // namespace

const char* nameOf(PortRole role) {
    switch (role) {
        case PortRole::NoLink: return "nolink";
        case PortRole::Listening: return "listening";
        case PortRole::Master: return "master";
        case PortRole::Passive: return "passive";
        case PortRole::Stopped: return "stopped";
    }
    return "unknown";
}

void Grandmaster::reconfigure(const Preset& preset, TimePoint now) {
    config_.preset = preset;
    dataset_.priority1 = preset.priority1;
    if (reference_ != nullptr) reference_->setLockWindow(preset.lockWindowNs);
    // The slaves are told of the new rates before they have to live with them.
    nextAnnounce_ = now;
    nextSync_ = std::min(nextSync_, now + logIntervalToNs(profile().logSyncInterval));
    std::printf("[ptpd] preset %s: profile %s, priority1 %u, lock window %lld ns\n",
                preset.name, preset.profile->name, static_cast<unsigned>(preset.priority1),
                static_cast<long long>(preset.lockWindowNs));
}

void Grandmaster::start(TimePoint now) {
    port_.clockIdentity = PTPClockIdentity::fromMAC(transport_.mac().data());
    port_.portNumber = 1;
    port_.domainNumber = profile().domainNumber;
    port_.majorSdoId = profile().majorSdoId;

    dataset_.clockIdentity = port_.clockIdentity;
    dataset_.priority1 = config_.preset.priority1;
    dataset_.priority2 = config_.priority2;
    dataset_.clockClass = kClockClassFree;
    dataset_.timeSource = kTimeSourceFree;
    dataset_.clockAccuracy = static_cast<uint8_t>(clock_.clockAccuracy());
    dataset_.currentUtcOffset = config_.currentUtcOffset;
    // The offset is a number this machine was told, not one it derived, so it
    // is announced as present but not as valid. A slave that needs UTC takes
    // it from somewhere it can trust.
    dataset_.currentUtcOffsetValid = false;

    nextStatus_ = now + std::chrono::seconds(1);
    nextLinkCheck_ = now + kLinkCheckPeriod;
    if (transport_.linkUp()) listen(now);

    std::printf("[ptpd] %s on %s: domain %u, sync log %d, announce log %d, "
                "delayreq log %d, clock %s, %s timestamps\n",
                config_.preset.profile->name, config_.interfaceName.c_str(),
                static_cast<unsigned>(port_.domainNumber),
                static_cast<int>(profile().logSyncInterval),
                static_cast<int>(profile().logAnnounceInterval),
                static_cast<int>(profile().logMinDelayReqInterval),
                clock_.name().c_str(),
                transport_.hardwareTimestamps() ? "hardware" : "software");
}

std::chrono::nanoseconds Grandmaster::announceInterval() const {
    return logIntervalToNs(profile().logAnnounceInterval);
}

void Grandmaster::listen(TimePoint now) {
    role_ = PortRole::Listening;
    listeningSince_ = now;
    masters_.clear();
}

/// Who is to announce on this segment (IEEE 1588-2008 sec 9.3). A tie cannot
/// be: the last thing compared is the identity.
void Grandmaster::elect(TimePoint now) {
    const PTPAnnounceData ours = announceDataOf(port_, dataset_);
    const std::optional<PTPAnnounceData> best = masters_.best(now);
    // While its Syncs are of no use to anybody, whoever announces is better.
    const bool distrusted = lostSyncs_.failing && now < lostSyncs_.retryAt;
    if (best && (distrusted || isBetterMaster(best->dataset, ours.dataset))) {
        giveWayTo(*best);
        return;
    }
    if (role_ == PortRole::Master) return;

    if (role_ == PortRole::Listening) {
        const auto listened = now - listeningSince_;
        // Twice as long while its Syncs are failing: a standby starts only
        // after three intervals without this port's Announces, and counts
        // from its second one.
        const auto window =
            announceInterval() * (kAnnounceReceiptTimeout * (lostSyncs_.failing ? 2 : 1));
        if (!best && listened < window) return;
        if (listened < window + kMaxExtraListening &&
            masters_.expectsBetterThan(ours.dataset, now)) {
            return;
        }
    }
    role_ = PortRole::Master;
    better_.reset();
    nextAnnounce_ = now;
    nextSync_ = now;
    std::printf("[ptpd] master\n");
}

void Grandmaster::giveWayTo(const PTPAnnounceData& better) {
    const bool news = role_ != PortRole::Passive || !better_ ||
                      better_->grandmasterId() != better.grandmasterId();
    role_ = PortRole::Passive;
    better_ = better;
    // Its Follow_Up would be a message of a master that no longer is one.
    pendingSync_.reset();
    // Syncs lost before are no part of a later run of them.
    lostSyncs_.inARow = 0;
    lostSyncs_.gaveWay = true;
    if (!news) return;
    std::printf("[ptpd] passive: %s is in charge, priority1 %u, clockClass %u\n",
                better.grandmasterId().toString().c_str(),
                static_cast<unsigned>(better.dataset.priority1),
                static_cast<unsigned>(better.dataset.clockClass));
}

void Grandmaster::hear(const PTPHeader& header, const uint8_t* message, TimePoint now) {
    PTPAnnounceData announce = ptpParseAnnounce(header, message);
    // Ourselves, relayed by a boundary clock.
    if (announce.grandmasterId() == port_.clockIdentity) return;
    announce.lastReceived = now;
    masters_.record(announce,
                    announceIntervalOf(announce.logAnnounceInterval, kPtpMinUsableLogInterval,
                                       kPtpMaxUsableLogInterval, announceInterval()),
                    kAnnounceReceiptTimeout);
}

std::optional<PTPAnnounceData> Grandmaster::inCharge() const {
    if (role_ == PortRole::Master) return announceDataOf(port_, dataset_);
    if (role_ == PortRole::Passive) return better_;
    return std::nullopt;
}

PortStatus Grandmaster::status() const {
    PortStatus status;
    status.role = role_;
    status.interfaceName = config_.interfaceName;
    status.presetName = config_.preset.name;
    status.profileName = config_.preset.profile->name;
    status.domain = port_.domainNumber;
    status.priority1 = dataset_.priority1;
    status.clockClass = dataset_.clockClass;
    status.clockName = clock_.name();
    status.hardwareTimestamps = transport_.hardwareTimestamps();
    status.syncsFailing = lostSyncs_.failing;
    status.clockIdentity = port_.clockIdentity;
    status.inCharge = inCharge();
    if (reference_ != nullptr) status.reference = reference_->status();
    status.counters = counters_;
    return status;
}

void Grandmaster::sendAnnounce() {
    uint8_t message[kAnnounceSize];
    const size_t length = buildAnnounce(message, sizeof(message), port_, dataset_,
                                        announceSequence_++, profile().logAnnounceInterval);

    std::string error;
    if (!transport_.sendGeneral(message, length, error)) {
        std::fprintf(stderr, "[ptpd] announce: %s\n", error.c_str());
        return;
    }
    ++counters_.announces;
}

void Grandmaster::sendSync(TimePoint now) {
    const uint16_t sequence = syncSequence_++;
    uint8_t sync[kSyncSize];
    const size_t length =
        buildSync(sync, sizeof(sync), port_, sequence, profile().logSyncInterval);

    std::string error;
    if (!transport_.sendEvent(sync, length, error)) {
        std::fprintf(stderr, "[ptpd] sync: %s\n", error.c_str());
        syncLost(now);
        return;
    }
    pendingSync_ = PendingSync{sequence, now};
}

void Grandmaster::sendFollowUp(uint16_t sequenceId, uint64_t transmitTimeNs) {
    uint8_t followUp[kFollowUpSize];
    const size_t length =
        buildFollowUp(followUp, sizeof(followUp), port_, sequenceId, profile().logSyncInterval,
                      moved(transmitTimeNs, config_.egressLatencyNs));
    std::string error;
    if (!transport_.sendGeneral(followUp, length, error)) {
        std::fprintf(stderr, "[ptpd] follow_up: %s\n", error.c_str());
        return;
    }
    ++counters_.syncs;
}

/// Sends the Follow_Up of the last Sync once its stamp is back. The next Sync
/// waits for that: a slave that gets them in another order pairs neither.
bool Grandmaster::followUpPendingSync(TimePoint now, std::string& error) {
    if (!pendingSync_) return true;

    uint16_t sequenceId = 0;
    uint64_t transmitTimeNs = 0;
    while (transport_.transmitTimestamp(sequenceId, transmitTimeNs)) {
        // The stamp of a Sync that was given up on, come late.
        if (sequenceId != pendingSync_->sequenceId) continue;
        pendingSync_.reset();
        if (!clockChecked_ && !clockStampsPackets(transmitTimeNs, error)) return false;
        clockChecked_ = true;
        if (lostSyncs_.failing) {
            std::printf("[ptpd] the Syncs are sent and stamped again\n");
            lostSyncs_.worksSince = now;
        }
        lostSyncs_.failing = false;
        lostSyncs_.inARow = 0;
        sendFollowUp(sequenceId, transmitTimeNs);
        return true;
    }

    if (now - pendingSync_->sentAt < std::chrono::milliseconds(config_.txTimeoutMs)) return true;

    // No stamp came back. Sending a Follow_Up carrying a time we did not
    // measure would be worse than sending none: the slave would correct
    // itself against a number that is not when the Sync left.
    const uint16_t unstamped = pendingSync_->sequenceId;
    pendingSync_.reset();
    syncLost(now);
    if (config_.verbose) {
        std::fprintf(stderr,
                     "[ptpd] sync %u went out with no transmit timestamp; "
                     "no Follow_Up sent (%llu so far)\n",
                     static_cast<unsigned>(unstamped), printable(counters_.syncsWithoutFollowUp));
    }
    return true;
}

/// A Sync that no slave can use: it did not go out, or nobody knows when.
void Grandmaster::syncLost(TimePoint now) {
    ++counters_.syncsWithoutFollowUp;
    if (++lostSyncs_.inARow >= kLostSyncsToStop) stopForLostSyncs(now);
}

/// Leaves the network to another master, if there is one. If nobody takes over
/// it tries again at once, and otherwise when retryAt says, which is also how
/// it finds out that its Syncs are of use again.
void Grandmaster::stopForLostSyncs(TimePoint now) {
    LostSyncs& lost = lostSyncs_;
    // Alone it tries every few seconds: the wait goes on, and nothing is said.
    if (!lost.failing || now >= lost.retryAt) {
        // One that worked for longer than the wait before it was no failure.
        const TimePoint since = lost.failing ? lost.retryAt : lost.worksSince;
        if (now >= since + lost.retryWait) {
            lost.retryWait = kFirstRetryWait;
        } else if (lost.gaveWay) {
            lost.retryWait = std::min(2 * lost.retryWait, kLongestRetryWait);
        }
        lost.gaveWay = false;
        lost.retryAt = now + lost.retryWait;
        std::fprintf(stderr,
                     "[ptpd] %d Syncs in a row not sent or not stamped: no longer the master, "
                     "and for %lld min any other one is given way to\n",
                     lost.inARow, static_cast<long long>(lost.retryWait.count()));
    }
    lost.failing = true;
    lost.inARow = 0;
    // Whom it has heard of may have gone quiet because of it, and a silence
    // that is its own doing must not make it the master again.
    listen(now);
}

/// Whether the packets are really stamped by the clock that is announced and
/// steered. The kernel said so when it was opened; this asks the first stamp.
/// Two clocks of one interface start at different times and are seconds apart
/// or years; the stamp and the reading that follows it, less than one.
bool Grandmaster::clockStampsPackets(uint64_t transmitTimeNs, std::string& error) const {
    if (!transport_.hardwareTimestamps()) return true;
    const uint64_t clockNs = clock_.currentTimeNs();
    const uint64_t apart =
        clockNs > transmitTimeNs ? clockNs - transmitTimeNs : transmitTimeNs - clockNs;
    if (apart < 1000000000ULL) return true;
    error = "a packet was stamped " + std::to_string(transmitTimeNs / 1000000000ULL) +
            " s when " + clock_.name() + " said " + std::to_string(clockNs / 1000000000ULL) +
            " s: that is not the clock that stamps the packets";
    return false;
}

void Grandmaster::handleDelayReq(const PTPHeader& header, uint64_t receiveTimeNs) {
    if (receiveTimeNs == 0 && !transport_.hardwareTimestamps()) {
        // Kernel stamps start a moment after they are asked for, and they are
        // of this same clock.
        receiveTimeNs = clock_.currentTimeNs();
    }
    if (receiveTimeNs == 0) {
        // Nothing can stand in for the NIC's own: a time nobody measured would
        // end up in the slave's path delay.
        if (counters_.unstampedRequests++ == 0) {
            const unsigned minorVersion = header.versionPTP >> 4;
            std::fprintf(stderr, "[ptpd] a Delay_Req of PTP 2.%u from %s has no timestamp and "
                         "gets no answer%s\n",
                         minorVersion,
                         header.sourcePortIdentity.clockIdentity.toString().c_str(),
                         minorVersion != 0 ? ": this NIC stamps PTP 2.0 only (in linuxptp, set "
                                             "ptp_minor_version 0)"
                                           : "");
        }
        return;
    }

    uint8_t response[kDelayRespSize];
    const size_t length =
        buildDelayResp(response, sizeof(response), port_, header.sourcePortIdentity,
                       header.sequenceId, profile().logMinDelayReqInterval,
                       moved(receiveTimeNs, -config_.ingressLatencyNs), header.correctionField);

    std::string error;
    if (!transport_.sendGeneral(response, length, error)) {
        std::fprintf(stderr, "[ptpd] delay_resp: %s\n", error.c_str());
        return;
    }
    ++counters_.delayResponses;
}

void Grandmaster::servicePort(PtpTransport::Channel channel, TimePoint now) {
    uint8_t buffer[kMaxMessageSize];
    size_t length = 0;
    uint64_t receiveTimeNs = 0;

    while (transport_.receive(channel, buffer, sizeof(buffer), length, receiveTimeNs)) {
        PTPHeader header{};
        if (!ptpParseHeader(buffer, length, header)) continue;
        if (!isForPort(header, port_)) continue;

        // A length that does not fit the type or the datagram, or a timestamp
        // that is not one: nothing in it can be answered.
        const PTPMessageCheck check = ptpCheckMessage(buffer, length);
        if (check == PTPMessageCheck::Malformed) {
            ++counters_.malformed;
            if (config_.verbose) {
                std::fprintf(stderr,
                             "[ptpd] malformed message, type 0x%x, from %s, dropped"
                             " (%llu so far)\n",
                             static_cast<unsigned>(header.getMessageType()),
                             header.sourcePortIdentity.clockIdentity.toString().c_str(),
                             printable(counters_.malformed));
            }
        }
        if (check != PTPMessageCheck::Ok) continue;

        switch (header.getMessageType()) {
            case PTPMessageType::Delay_Req:
                if (role_ == PortRole::Master) handleDelayReq(header, receiveTimeNs);
                break;

            case PTPMessageType::Pdelay_Req:
                if (counters_.peerDelayRequests++ == 0) {
                    std::fprintf(stderr,
                                 "[ptpd] %s measures the peer delay; this port answers "
                                 "end-to-end delay requests only\n",
                                 header.sourcePortIdentity.clockIdentity.toString().c_str());
                }
                break;

            case PTPMessageType::Announce:
                hear(header, buffer, now);
                break;

            default:
                break;
        }
    }
}

void Grandmaster::followTheReference(TimePoint now) {
    if (reference_ == nullptr) return;

    // Not while a stamp is awaited: on a Compute Module 5 it comes over the
    // same slow bus that moving the clock takes. The age of a lock is another
    // matter, and is looked at whatever is awaited.
    if (pendingSync_) {
        reference_->checkAge(now);
    } else {
        reference_->service(now);
    }
    announceLockState();
}

void Grandmaster::announceLockState() {
    const ReferenceStatus& status = reference_->status();
    if (status.locked == announcedLocked_) return;

    // The dataset changes between one Announce and the next, which is exactly
    // when it should: a clock that has stopped being locked has to stop
    // saying so before the next device decides to follow it.
    announcedLocked_ = status.locked;
    dataset_.clockClass = status.locked ? kClockClassLocked : kClockClassFree;
    dataset_.timeSource = status.locked ? kTimeSourceLocked : kTimeSourceFree;

    std::printf("[ptpd] reference %s: offset %lld ns, drift %.1f ns/s, "
                "announcing clockClass %u\n",
                status.locked ? "locked" : "lost",
                static_cast<long long>(status.offsetNs), status.driftNsps,
                static_cast<unsigned>(dataset_.clockClass));
}

void Grandmaster::reportStatus() {
    // One line a second, whatever is happening, because a daemon that only
    // speaks when something is wrong is a daemon nobody can tell apart from a
    // stopped one. Counters and not rates: a rate averages a gap away.
    // Three states, and the second word of the line is which one: internal is
    // the NIC's own crystal, external is the pulse arriving on the PHC's
    // input, waiting is a reference that is configured and not being
    // followed -- no edge yet, the servo still settling, or the edges gone.
    const ReferenceStatus reference =
        reference_ != nullptr ? reference_->status() : ReferenceStatus{};

    // Before it, what the port is doing (PortRole): only a master sends.
    std::printf("[ptpd] %-9s  %-8s  clockClass %u  announce %llu  sync %llu  delay_resp %llu"
                "  no-followup %llu  %s",
                nameOf(role_), nameOf(reference.state()),
                static_cast<unsigned>(dataset_.clockClass),
                printable(counters_.announces), printable(counters_.syncs),
                printable(counters_.delayResponses), printable(counters_.syncsWithoutFollowUp),
                transport_.hardwareTimestamps() ? "hw" : "sw");
    if (lostSyncs_.failing) std::printf("  syncs failing");

    if (reference.available) {
        std::printf("  offset %+lld ns  drift %+.1f ns/s  edges %llu (%llu dropped,"
                    " last %.1f s ago)",
                    static_cast<long long>(reference.offsetNs), reference.driftNsps,
                    printable(reference.edges), printable(reference.rejected),
                    reference.secondsSinceEdge);
    }
    std::printf("\n");
}

/// The clock may live in the PHY, and there it stops without a carrier: what
/// it says is an old time until it has been put on the pulse again.
void Grandmaster::checkLink(TimePoint now) {
    if (now < nextLinkCheck_) return;
    advance(nextLinkCheck_, kLinkCheckPeriod, now);
    const bool up = transport_.linkUp();
    if (up == (role_ != PortRole::NoLink)) return;

    if (!up) {
        role_ = PortRole::NoLink;
        better_.reset();
        pendingSync_.reset();
        std::printf("[ptpd] no link on %s\n", config_.interfaceName.c_str());
        if (reference_ == nullptr) return;
        reference_->restart(now, false);
        announceLockState();
        return;
    }

    std::string error;
    if (!transport_.rejoin(error)) {
        if (!rejoinRefused_) std::fprintf(stderr, "[ptpd] %s: trying again\n", error.c_str());
        rejoinRefused_ = true;
        return;
    }
    rejoinRefused_ = false;
    std::printf("[ptpd] link on %s\n", config_.interfaceName.c_str());
    discardAll(now);
    clockChecked_ = false;
    lostSyncs_ = {};
    listen(now);
    // The driver may have been told to forget the pulse as well.
    if (reference_ != nullptr) reference_->restart(now, true);
}

/// Everything that arrives without a link was sent, or stamped, before.
void Grandmaster::discardAll(TimePoint now) {
    uint8_t buffer[kMaxMessageSize];
    size_t length = 0;
    uint64_t timeNs = 0;
    uint16_t sequenceId = 0;
    for (const auto channel : {PtpTransport::Channel::Event, PtpTransport::Channel::General}) {
        while (transport_.receive(channel, buffer, sizeof(buffer), length, timeNs)) {
        }
    }
    while (transport_.transmitTimestamp(sequenceId, timeNs)) {
    }
    if (reference_ != nullptr) reference_->discard(now);
}

bool Grandmaster::tick(TimePoint now, std::string& error) {
    checkLink(now);
    if (now >= nextStatus_) {
        reportStatus();
        advance(nextStatus_, std::chrono::seconds(1), now);
    }
    if (role_ == PortRole::NoLink) {
        discardAll(now);
        return true;
    }

    servicePort(PtpTransport::Channel::General, now);
    elect(now);
    servicePort(PtpTransport::Channel::Event, now);
    if (!followUpPendingSync(now, error)) return false;
    // Here, between the end of one Sync and the next: with stamps that take
    // longer than the Syncs are apart, or do not come, it is the only moment
    // when none is awaited.
    followTheReference(now);
    if (role_ != PortRole::Master) return true;

    if (now >= nextAnnounce_) {
        sendAnnounce();
        advance(nextAnnounce_, announceInterval(), now);
    }
    if (now >= nextSync_ && !pendingSync_) {
        sendSync(now);
        advance(nextSync_, logIntervalToNs(profile().logSyncInterval), now);
    }
    return true;
}

}  // namespace AES67::LinuxPtpd
