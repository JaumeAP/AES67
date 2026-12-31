//
// Grandmaster.h
// AES67 Linux PTP daemon
// The port itself: what it sends, when, and what it answers.
//
// A master and never a slave. It listens before it says anything, gives way to
// a better master (IEEE 1588-2008 sec 9.3, with the comparison and the table
// of masters that the rest of the repository uses) and comes back when that
// one is gone. While another is in charge it sends nothing, and goes on
// following its own reference: it does not follow the other master. A port
// whose Syncs do not go out, or get no transmit timestamp, stops being the
// master too, and tries again after a while.
//
// Platform-free: the network, the clock and the pulse are interfaces, and the
// time it works by is handed to it.
//
#pragma once

#include "GrandmasterConfig.h"
#include "PortStatus.h"
#include "PtpTransport.h"
#include "PtpWire.h"
#include "ReferenceLoop.h"

#include "NetworkEngine/PTP/PTPClockSource.h"
#include "NetworkEngine/PTP/PTPForeignMasterTable.h"
#include "Profiles/PtpProfiles.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace AES67::LinuxPtpd {

class Grandmaster {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    /// `reference` is optional: without one this announces a free-running
    /// clock, which is what the announced clockClass then says.
    Grandmaster(PtpTransport& transport, PTPClockSource& clock, const GrandmasterConfig& config,
                ReferenceLoop* reference = nullptr)
        : transport_(transport), clock_(clock), config_(config), reference_(reference) {}

    /// Builds the announce dataset from the clock and begins to listen.
    void start(TimePoint now);

    /// Everything that is due at `now`, to be called over and over. One
    /// thread: at PTP rates there is nothing to gain from two, and a single
    /// thread is one fewer thing that can see a half-written dataset. False
    /// with `error` set when it cannot go on.
    bool tick(TimePoint now, std::string& error);

    /// Changes the preset while running. The clock and its lock stay as they
    /// are, and so do the domain and the sequence numbers.
    void reconfigure(const Preset& preset, TimePoint now);

    const PortCounters& counters() const { return counters_; }
    PortRole role() const { return role_; }
    std::optional<PTPAnnounceData> inCharge() const;
    PortStatus status() const;

private:
    /// A Sync that has gone out and whose time of departure is awaited.
    struct PendingSync {
        uint16_t sequenceId;
        TimePoint sentAt;
    };

    /// What is known of the Syncs that no slave can use, not sent or not
    /// stamped. Nothing of it outlives a loss of the link.
    struct LostSyncs {
        int inARow = 0;
        /// There were too many in a row, and none has got its stamp since.
        bool failing = false;
        TimePoint worksSince{};  ///< when the first one after failing got its stamp
        TimePoint retryAt{};     ///< until then any other master is given way to
        std::chrono::minutes retryWait{0};
        bool gaveWay = false;    ///< to another master, since the last stop
    };

    const PtpProfileSettings& profile() const { return config_.preset.profile->settings; }
    void checkLink(TimePoint now);
    void discardAll(TimePoint now);
    void announceLockState();
    void listen(TimePoint now);
    void elect(TimePoint now);
    void giveWayTo(const PTPAnnounceData& better);
    void hear(const PTPHeader& header, const uint8_t* message, TimePoint now);
    std::chrono::nanoseconds announceInterval() const;
    void sendAnnounce();
    void sendSync(TimePoint now);
    void sendFollowUp(uint16_t sequenceId, uint64_t transmitTimeNs);
    bool followUpPendingSync(TimePoint now, std::string& error);
    void syncLost(TimePoint now);
    void stopForLostSyncs(TimePoint now);
    void followTheReference(TimePoint now);
    void reportStatus();
    void servicePort(PtpTransport::Channel channel, TimePoint now);
    void handleDelayReq(const PTPHeader& header, uint64_t receiveTimeNs);
    bool clockStampsPackets(uint64_t transmitTimeNs, std::string& error) const;

    PtpTransport& transport_;
    PTPClockSource& clock_;
    GrandmasterConfig config_;
    ReferenceLoop* reference_ = nullptr;
    bool announcedLocked_ = false;

    PortContext port_{};
    AnnounceDataset dataset_{};

    TimePoint nextAnnounce_{};
    TimePoint nextSync_{};
    TimePoint nextStatus_{};
    TimePoint nextLinkCheck_{};
    PortRole role_ = PortRole::NoLink;
    TimePoint listeningSince_{};
    PTPForeignMasterTable masters_;
    std::optional<PTPAnnounceData> better_;  ///< who is given way to, while Passive
    bool rejoinRefused_ = false;
    std::optional<PendingSync> pendingSync_;
    bool clockChecked_ = false;
    LostSyncs lostSyncs_;

    uint16_t announceSequence_ = 0;
    uint16_t syncSequence_ = 0;
    PortCounters counters_{};
};

}  // namespace AES67::LinuxPtpd
