//
// Grandmaster.h
// AES67 Linux PTP daemon
// The port itself: what it sends, when, and what it answers.
//
// A master and never a slave. It listens before it says anything, gives way to
// a better master (IEEE 1588-2008 sec 9.3, with the comparison and the table
// of masters that the rest of the repository uses) and comes back when that
// one is gone. While another is in charge it sends nothing, and goes on
// following its own reference: it does not follow the other master.
//
// Platform-free: the network, the clock and the pulse are interfaces, and the
// time it works by is handed to it.
//
#pragma once

#include "GrandmasterConfig.h"
#include "PtpTransport.h"
#include "PtpWire.h"
#include "ReferenceLoop.h"

#include "NetworkEngine/PTP/PTPClockSource.h"
#include "NetworkEngine/PTP/PTPForeignMasterTable.h"
#include "Profiles/PtpProfiles.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

namespace AES67::LinuxPtpd {

enum class PortRole {
    NoLink,     ///< the interface is down or has no carrier
    Listening,  ///< finding out who else is there; nothing sent yet
    Master,
    Passive,  ///< a better master is in charge; nothing sent
};

const char* nameOf(PortRole role);

class Grandmaster {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    /// Counters rather than rates: a rate hides a gap, and a gap is the thing
    /// worth seeing.
    struct Counters {
        uint64_t announces = 0;
        uint64_t syncs = 0;                 ///< with their Follow_Up
        uint64_t syncsWithoutFollowUp = 0;  ///< no stamp came back for them
        uint64_t delayResponses = 0;
        uint64_t malformed = 0;
        uint64_t unstampedRequests = 0;  ///< Delay_Req that cannot be answered
        uint64_t peerDelayRequests = 0;  ///< of a mechanism this port does not do
    };

    /// `reference` is optional: without one this announces a free-running
    /// clock, which is what the announced clockClass then says.
    Grandmaster(PtpTransport& transport, PTPClockSource& clock, const GrandmasterConfig& config,
                ReferenceLoop* reference = nullptr)
        : transport_(transport), clock_(clock), config_(config), reference_(reference) {}

    /// Resolves the profile and builds the announce dataset from the clock.
    /// Fails when the profile name is not one of the shared table's.
    bool start(TimePoint now, std::string& error);

    /// Runs until `running` goes false. One thread: at PTP rates there is
    /// nothing to gain from two, and a single thread is one fewer thing that
    /// can see a half-written dataset. False with `error` set when it cannot
    /// go on.
    bool run(const std::atomic<bool>& running, std::string& error);

    /// What run() does over and over: everything that is due at `now`.
    bool tick(TimePoint now, std::string& error);

    const Counters& counters() const { return counters_; }
    PortRole role() const { return role_; }

    /// What is announced by the grandmaster in charge: this one, the better
    /// one it gives way to, or nobody while there is no telling.
    std::optional<PTPAnnounceData> inCharge() const;

private:
    /// A Sync that has gone out and whose time of departure is awaited.
    struct PendingSync {
        uint16_t sequenceId;
        TimePoint sentAt;
    };

    static const PtpProfile* usableProfile(const std::string& name, std::string& error);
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

    const PtpProfile* profile_ = nullptr;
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
    bool stampingRefused_ = false;
    std::optional<PendingSync> pendingSync_;
    bool clockChecked_ = false;

    uint16_t announceSequence_ = 0;
    uint16_t syncSequence_ = 0;
    Counters counters_{};
};

}  // namespace AES67::LinuxPtpd
