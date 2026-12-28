/// @file StreamManager.h
/// @brief Central coordinator for all AES67 RX and TX streams.

#pragma once

#include "Shared/Types.h"
#include "Shared/RingBuffer.hpp"
#include "Driver/SDPParser.h"
#include "Profiles/CompatibilityProfile.h"
#include "NetworkEngine/NetworkUtils.h"
#include "NetworkEngine/ProfileAdapter.h"
#include "NetworkEngine/SinkFollow.h"
#include "NetworkEngine/StreamChannelMapper.h"
#include "NetworkEngine/RepeatingTask.h"
#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/UnloadedStreams.h"
#include "RTP/RTPReceiver.h"
#include "RTP/RTPTransmitter.h"
#include "PTP/PTPClock.h"
#include "PTP/StreamClocks.h"
#include <chrono>
#include <map>
#include <memory>
#include <atomic>
#include <mutex>
#include <functional>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace AES67 {

/// Central coordinator for all AES67 streams (receivers, transmitters, channel mapping).
///
/// @warning NOT REAL-TIME SAFE. All public methods acquire a mutex. Never call from
/// the Core Audio IO thread or any RT-constrained thread. Safe to call from
/// initialization, UI/manager app, or control threads.
class StreamManager {
public:
    using DeviceChannelBuffers = std::array<SPSCRingBuffer<float>, 128>;
    using StreamCallback = std::function<void(const StreamInfo&)>;

    /// @param inputChannels  Ring buffers written by RTP receivers (RX path).
    /// @param outputChannels Ring buffers read by RTP transmitters (TX path).
    StreamManager(DeviceChannelBuffers& inputChannels, DeviceChannelBuffers& outputChannels);
    /// How often the clocks that streams wait for are looked at.
    static constexpr std::chrono::milliseconds kLockCheckInterval{200};

    /// With other clocks than those of this host, and other settings than its
    /// file. A test gives clocks that lock when it says so. They outlive this.
    StreamManager(DeviceChannelBuffers& inputChannels, DeviceChannelBuffers& outputChannels,
                  DomainClocks& clocks,
                  std::unique_ptr<StreamConfigManager> saved = std::make_unique<StreamConfigManager>(),
                  std::chrono::milliseconds lockCheckInterval = kLockCheckInterval);
    ~StreamManager();

    // Prevent copy/move
    StreamManager(const StreamManager&) = delete;
    StreamManager& operator=(const StreamManager&) = delete;

    /// Full PTP diagnostic snapshot for a domain (default 0 — every stream
    /// this driver serves defaults to domain 0 unless its SDP says
    /// otherwise). What AES67Device's custom property
    /// (Shared/CustomProperties.h) serves to ManagerApp.
    PTPDiagnostics getPTPDiagnostics(int domain = 0);

    /// Caps how many device channels RX streams may be assigned. Feeds
    /// StreamChannelMapper::setUsableChannelCount() (restricts the index
    /// range addStream()'s auto-assignment searches) AND the aggregate RX
    /// total canAddStream() checks (covers explicit-mapping RX too, which
    /// bypasses auto-assignment). AES67Device passes the user's persisted
    /// DeviceChannelSettings.rx here at startup.
    void setUsableChannelCount(size_t count) {
        mapper_.setUsableChannelCount(count);
        usableRxChannelCount_.store(static_cast<uint32_t>(count), std::memory_order_relaxed);
    }

    /// Caps how many device channels TX streams may be assigned, in total
    /// across every createTxStream()/createTxStreamFlows() call while this
    /// setting is active. TX streams always specify their own device
    /// channels explicitly (no auto-assignment to restrict the index range
    /// of), so this is purely the aggregate check — same mechanism as
    /// CompatibilityProfile::maxTotalChannels, just user-driven instead of
    /// profile-driven. AES67Device passes DeviceChannelSettings.tx here.
    void setUsableTxChannelCount(size_t count) {
        usableTxChannelCount_.store(static_cast<uint32_t>(count), std::memory_order_relaxed);
    }

    /// How many 8-channel flows this driver's TX flows should be shifted
    /// by on the wire — the amplifier-unit selection, expressed the only
    /// way it actually shows up in the protocol. Under the Dolby Atmos
    /// Connect scheme (CompatibilityProfile::useFixedMulticastWith
    /// PerFlowSourcePort) consecutive units take consecutive source-port
    /// blocks: unit 1 sends from 6518+, unit 2 (32 channels later) from
    /// 6522+, and so on. Feeding "unit 2" therefore means starting the
    /// source-port walk 4 flows in, which is exactly what this offset
    /// does. AES67Device computes it from the persisted
    /// AmplifierUnitSettings and the selected TX channel count.
    ///
    /// Ignored entirely under any profile that doesn't use per-flow
    /// source ports — those distinguish flows by multicast address, where
    /// a port offset would mean nothing.
    void setTxFlowPortOffset(uint32_t flows) {
        txFlowPortOffset_.store(flows, std::memory_order_relaxed);
    }

    /// Safety cushion, in samples, that a receiver accumulates before it
    /// starts handing audio to Core Audio. Higher survives worse network
    /// jitter; every sample of it is latency.
    ///
    /// 0 (default) keeps this receiver's own long-standing cushion of 6
    /// packets. The AES67 Linux daemon calls this playout_delay and sets
    /// it per sink; Dolby's DMA manual calls it Safety Buffer and
    /// documents 0-50 samples for exactly the same symptom, brief dropouts
    /// from network trouble. Two independent sources describing the same
    /// control is why it's expressed in samples here rather than packets,
    /// even though packets is what the receiver counts.
    ///
    /// Applied when a stream is created, so changing it affects streams
    /// added afterwards.
    void setPlayoutDelaySamples(uint32_t samples) {
        playoutDelaySamples_.store(samples, std::memory_order_relaxed);
    }
    uint32_t getPlayoutDelaySamples() const {
        return playoutDelaySamples_.load(std::memory_order_relaxed);
    }

    /// Whether this driver runs a PTP clock at all.
    ///
    /// When enabled, adding a stream starts (or joins) a PTPClock for that
    /// stream's PTP domain, so the clock disciplines against the network's
    /// grandmaster and getPTPDiagnostics() reports something real instead
    /// of PTPDiagnostics{}'s disconnected defaults. Before this existed,
    /// nothing in the driver path ever called
    /// PTPClockManager::getClockForDomain(), so the whole PTP subsystem —
    /// slave, master, BMCA, arbitrator — was compiled and never run.
    /// The clock then runs until PTP is disabled or this manager goes, also
    /// with no stream left: it may be the grandmaster of the network, and a
    /// stream that comes back would have to wait for a new one to lock.
    ///
    /// Off by default, deliberately. Starting PTP opens multicast sockets
    /// and threads on a path that has been verified against real hardware
    /// without them; this is the one change here that can't be checked by
    /// building and running the tests. Turn it on knowingly.
    void setPTPEnabled(bool enabled);
    bool isPTPEnabled() const { return clocks_.enabled(); }

    /// Whether a stream carries no audio until the PTP clock of its domain has
    /// locked. Off by default even when PTP is enabled: on a system that
    /// currently carries audio without any PTP at all, switching this on can
    /// only ever take audio away. Meaningless unless setPTPEnabled(true).
    ///
    /// A stream that has to wait is a stream like any other: it has its id and
    /// its channels, it is listed, saved, moved and removed, and its clock
    /// runs. Its state is StreamState::WaitingForLock, and it starts by itself
    /// when the clock locks.
    ///
    /// The lock is asked for once. When it is lost later the stream goes on: a
    /// sender counts its timestamps on from where they were, and stopping for a
    /// change of grandmaster would cost more than it saves.
    void setRequirePTPLock(bool require) { clocks_.setRequireLock(require); }
    bool getRequirePTPLock() const { return clocks_.requiresLock(); }

    /// No stream that waits starts any more, and no callback comes from that,
    /// once this returns. For the owner of the callbacks, before it goes.
    void stopLockWatch() { lockWatch_.stop(); }

    /// Whether to allow streams locked to different PTP grandmasters to
    /// coexist. Two streams disciplined by different grandmasters drift
    /// against each other — slowly, and audibly long before anything looks
    /// broken — so by default the second one is refused with the mismatch
    /// named. The AES67 Linux daemon exposes the same escape hatch per
    /// sink as `ignore_refclk_gmid`; this is driver-wide.
    ///
    /// Only streams that actually declare a grandmaster (SDP a=ts-refclk)
    /// are compared. A stream that declares none is never refused on this
    /// ground — silence isn't disagreement.
    void setIgnoreRefClockMismatch(bool ignore) {
        ignoreRefClockMismatch_.store(ignore, std::memory_order_relaxed);
        ++localChanges_;
    }
    bool getIgnoreRefClockMismatch() const {
        return ignoreRefClockMismatch_.load(std::memory_order_relaxed);
    }

    /// The PTP grandmaster every current stream is locked to, or empty if
    /// no stream has declared one. What canAddStream() compares against.
    std::string getActiveGrandmaster() const;

    /// Which flavour of AoIP gear this driver is being pointed at. Every
    /// stream added from here on is validated against the profile's limits
    /// (canAddStream). Defaults to AES67, which imposes only AES67's own
    /// mandatory configuration. See CompatibilityProfile.h.
    void setCompatibilityProfile(CompatibilityProfileKind kind);
    CompatibilityProfileKind getCompatibilityProfileKind() const;

    //
    // Stream Management - RX
    //

    /// Add an RX stream with automatic channel assignment. Returns the new
    /// StreamID, or a null one: `errorOut`, when given, then says why.
    StreamID addStream(const SDPSession& sdp, std::string* errorOut = nullptr);

    /// Add an RX stream with explicit channel mapping.
    StreamID addStream(const SDPSession& sdp, const ChannelMapping& mapping,
                       std::string* errorOut = nullptr);

    /// Import an RX stream from an SDP file on disk.
    StreamID importSDPFile(const std::string& filepath);

    /// Import an RX stream from wherever the description is published: a
    /// local path, file://, http:// or rtsp:// (DESCRIBE). The reference
    /// Linux daemon takes a URL here, and gear that publishes its own SDP
    /// is the normal case in an installation. `errorOut`, when given, says
    /// why nothing came back.
    StreamID importSDPURL(const std::string& url, std::string* errorOut = nullptr);

    /// Removes a stream, from the settings file too. That goes for one of
    /// getUnloadedStreams() as well. When both have the id, for the one that is
    /// loaded.
    bool removeStream(const StreamID& id);

    // Remove all streams
    void removeAllStreams();

    //
    // Stream Management - TX
    //

    /// Create a TX stream that reads from device output channels and sends RTP.
    /// The session it announces is NetworkEngine/TxSession.h's
    /// announcedTxSession(), shared with the interop simulations so that a
    /// change here reaches them.
    /// sourcePort binds the transmitter's local UDP port explicitly instead
    /// of leaving it kernel-assigned — 0 (default) for every profile but
    /// DMA. See CompatibilityProfile::useFixedMulticastWithPerFlowSourcePort.
    /// Null when it was refused, and `errorOut` says why.
    StreamID createTxStream(
        const std::string& name,
        const std::string& multicastIP,
        uint16_t port,
        uint16_t numChannels,
        const ChannelMapping& mapping,
        uint16_t sourcePort = 0,
        int dscp = -1,
        std::string* errorOut = nullptr
    );

    /// Creates a TX stream of any width as one or more flows. A flow
    /// carries the most channels that fit in one Ethernet frame at the
    /// device's sample rate and 1 ms (PacketBudget: 10 of L24 at 48 kHz,
    /// 5 at 96 kHz), capped by the active profile's maxChannelsPerFlow --
    /// 8 for AES67 and Dante, which is what Dante Controller does when
    /// you tick more than 8 channels -- and by
    /// StreamChannelMapper::kMaxChannelsPerFlow.
    ///
    /// Addressing depends on the active profile's
    /// CompatibilityProfile::useFixedMulticastWithPerFlowSourcePort:
    ///  - false (default — AES67/Dante convention): flow N gets
    ///    `baseMulticastIP` with its last octet advanced by N (so
    ///    239.69.1.10 with 24 channels becomes .10, .11, .12), all flows
    ///    share `port` as both destination port and (kernel-assigned)
    ///    source port.
    ///  - true (the Dolby DMA profile's real wire scheme): every flow
    ///    shares `baseMulticastIP` and `port` as a fixed RTP destination
    ///    port; flow N instead binds source port `port + 1 + N` (so
    ///    port 6517 with 24 channels becomes source ports 6518, 6519,
    ///    6520 — matches the DMA's own documented defaults exactly when
    ///    the caller passes 6517).
    /// Either way, each flow gets the next block of device channels
    /// starting from `mapping.deviceChannelStart`, and each is a normal stream created
    /// through createTxStream(), so nothing downstream needs to know these
    /// were grouped.
    ///
    /// Returns every created StreamID, or an empty vector on failure —
    /// partial flows are rolled back rather than left half-configured. A
    /// base IP whose last octet would exceed 255, or a source port that
    /// would exceed 65535, fails outright.
    std::vector<StreamID> createTxStreamFlows(
        const std::string& baseName,
        const std::string& baseMulticastIP,
        uint16_t port,
        uint16_t numChannels,
        const ChannelMapping& mapping,
        int dscp = -1
    );

    // Export stream to SDP file
    bool exportSDPFile(const StreamID& id, const std::string& filepath);

    //
    // Channel Mapping
    //

    // Update channel mapping for a stream
    bool updateMapping(const StreamID& id, const ChannelMapping& newMapping);

    // Get mapping for a stream
    std::optional<ChannelMapping> getMapping(const StreamID& id) const;

    /// The local UDP port a transmit stream was bound to, or 0 when the
    /// kernel chose it. Nothing for a receive stream or an id that is gone.
    std::optional<uint16_t> getSourcePort(const StreamID& id) const;

    // Get all mappings
    std::vector<ChannelMapping> getAllMappings() const;

    //
    // Query
    //

    /// Every stream there is, whatever its state: also one that waits for a PTP
    /// lock or could not start.
    std::vector<StreamInfo> getActiveStreams() const;

    // Full SDP of every TX stream - the sources this driver offers, for SAP
    // announcement so other AES67/Dante gear can discover and subscribe.
    std::vector<SDPSession> getTransmitSessions() const;

    /// The receive streams, the counterpart of the above: what this driver
    /// takes off the network rather than what it offers. Both are needed
    /// to describe this device to a registry, and the two collections have
    /// always been one map with a flag.
    std::vector<SDPSession> getReceiveSessions() const;

    /// The same with the id of each, for whoever acts on one of them: two
    /// streams can have one name.
    std::vector<std::pair<StreamID, SDPSession>> getReceiveStreams() const;

    // Auto sink-follow (RAVENNA auto_sinks_update): given all that is announced
    // now, re-point any RECEIVE stream whose source moved onto the
    // source's new transport (multicast address, port, sample rate, encoding,
    // ptime, payload type, source filter) or PTP domain, preserving the
    // sink's device-channel mapping, and its source filter too when a
    // controller chose it. Streams are matched by the sender's session name
    // AND SDP origin address, both of which have to be known, plus the unicast
    // source address when both sides carry one and neither has a filter. A
    // session with no name is matched by its whole o= identity instead. A
    // change in channel count is deliberately NOT followed (it would force a
    // device-channel re-map that could collide with neighbouring streams) —
    // refused and logged instead. The decision is SinkFollower's
    // (NetworkEngine/SinkFollow.h). Returns how many receive streams were
    // changed. A no-op unless setAutoSinkFollow(true) (the default).
    //
    // For a call about once a second, whether anything new was heard or not:
    // what the packets say changes without that. `announced` holds only what
    // came from the host it names as its origin, as SessionReader gives it.
    size_t followAnnounced(std::vector<AnnouncedSession> announced,
                           SinkFollower::TimePoint now = std::chrono::steady_clock::now());

    /// How long a description that could not be followed is left alone, unless
    /// something on this side changes before. A try costs a run of `netstat`,
    /// and when the new receiver does not start, a gap in the old one.
    static constexpr std::chrono::seconds kRefusedFor{60};

    /// Points one receive stream at what `wanted` describes. It stays the same
    /// stream: its id, its name, its whole channel mapping, the interface it
    /// listens on and the depth of its buffer are kept, and only its receiver
    /// is replaced. Where it already listens there, it takes on whose stream
    /// that is and nothing is interrupted, unless that is on another PTP domain
    /// whose lock it has to wait for.
    ///
    /// `wanted` has the sender's session name, which is what the stream is
    /// followed by from then on.
    ///
    /// This is what a controller's patch asks for, by naming the sink. It is
    /// held to no name and to no address, and setAutoSinkFollow() does not
    /// switch it off: somebody pressed a crosspoint.
    ///
    /// False, with the stream left as it was, when there is no such receive
    /// stream, the channel count is another one, this device cannot carry what
    /// is described, or the new receiver does not start. In that last case the
    /// old one is started again, which can fail as well: the stream is then
    /// silent until audio restarts, and the log says so.
    bool repointReceiveStream(const StreamID& id, const SDPSession& wanted);

    /// Has one sender transmit to another address and port. It stays the same
    /// stream: its id, its name, its channel mapping, its source port and its
    /// DSCP are kept, and so is its clock.
    ///
    /// False when there is no such sender, this device cannot send there or the
    /// new transmitter does not start, and `errorOut` says why. The sender then
    /// goes on where it was, with the one exception that
    /// repointReceiveStream() has.
    bool repointTransmitStream(const StreamID& id, const std::string& address, uint16_t port,
                               std::string* errorOut = nullptr);

    // Effective DSCP for a transmit stream: the stream's own override when
    // set (>= 0), else the active profile's recommendedDscp. Inline + static
    // so it is unit-testable without a live StreamManager. -1 out means leave
    // the socket unmarked.
    static int resolveEffectiveDscp(int perSourceDscp, int profileDscp) {
        return perSourceDscp >= 0 ? perSourceDscp : profileDscp;
    }

    // Enable/disable auto sink-follow. On by default; a source that never
    // changes its SDP is unaffected either way.
    void setAutoSinkFollow(bool enabled);
    bool isAutoSinkFollow() const {
        return autoSinkFollowEnabled_.load(std::memory_order_relaxed);
    }

    /// What finds the address of an interface when a sink is re-pointed, given
    /// its name, or nothing for the one this host would choose. Set before
    /// anything else is called; a test gives an address that has changed.
    void setInterfaceResolver(std::function<std::string(const std::string&)> resolver) {
        resolveInterface_ = std::move(resolver);
    }

    // Get stream info
    std::optional<StreamInfo> getStreamInfo(const StreamID& id) const;

    // Check if stream exists
    bool hasStream(const StreamID& id) const;

    // Get stream count
    size_t getStreamCount() const;

    //
    // Validation
    //

    // Check if stream can be added. isTransmit distinguishes an RX stream
    // (addStream) from a TX one (createTxStream) — the active profile's
    // direction/maxTotalChannels are checked per-direction. Defaults to
    // false (RX) for callers that predate this distinction.
    bool canAddStream(const SDPSession& sdp, bool isTransmit = false, std::string* errorOut = nullptr) const;

    // Get detailed error message for why stream can't be added
    std::string getAddStreamError(const SDPSession& sdp, bool isTransmit = false) const;

    //
    // Device State
    //

    /// Notify that Core Audio IO has started or stopped.
    /// When active, starts all dormant receivers/transmitters; when inactive, stops them.
    void setIOActive(bool active);

    // Set current device sample rate (validates against streams)
    bool setDeviceSampleRate(double sampleRate);

    // Get current device sample rate
    double getDeviceSampleRate() const { return currentDeviceSampleRate_; }

    // Get available channel count
    size_t getAvailableChannelCount() const;

    //
    // Configuration Persistence
    //

    /// Loads the streams of the settings file, and says whether there was
    /// anything to load. Once, before any is added: one that runs already would
    /// count as not loaded. Read does not say that a stream came of it: see
    /// getUnloadedStreams().
    SavedStatus loadSavedStreams();

    /// What loadSavedStreams() found in the file and did not load: what is
    /// disabled, refused or cannot be read. It stays in the file, through every
    /// save, until removeStream() or until the same stream is added again.
    std::vector<UnloadedStream> getUnloadedStreams() const;

    /// Persist all current streams to disk, and those that were not loaded.
    bool saveAllStreams();

    // Enable/disable auto-save (automatically save after add/remove/update)
    void setAutoSave(bool enabled) { autoSaveEnabled_ = enabled; }

    // Get auto-save state
    bool isAutoSaveEnabled() const { return autoSaveEnabled_; }

    //
    // Callbacks
    //

    // Register callback for stream added
    void setStreamAddedCallback(StreamCallback callback) {
        setCallback(streamAddedCallback_, std::move(callback));
    }

    // Register callback for stream removed
    void setStreamRemovedCallback(StreamCallback callback) {
        setCallback(streamRemovedCallback_, std::move(callback));
    }

    // Register callback for stream status changed
    void setStreamStatusCallback(StreamCallback callback) {
        setCallback(streamStatusCallback_, std::move(callback));
    }

private:
    void setCallback(StreamCallback& which, StreamCallback callback) {
        const std::lock_guard<std::mutex> lock(callbacksMutex_);
        which = std::move(callback);
    }
    /// Calls it with no lock held, if there is one.
    void notify(const StreamCallback& which, const StreamInfo& info);

    // Internal stream state
    struct ManagedStream {
        SDPSession sdp;
        ChannelMapping mapping;
        std::unique_ptr<RTPReceiver> receiver;
        std::unique_ptr<RTPTransmitter> transmitter;
        StreamInfo info;
        bool isTransmit{false};
        /// The local UDP port a transmitter was bound to, 0 when the kernel
        /// chose one. Kept because it is not in the SDP and not derivable:
        /// under the Dolby scheme the source port is what identifies a flow,
        /// so re-creating a flow without it puts two flows on one port.
        uint16_t sourcePort{0};
        /// What the saved file asked for, kept for a receiver that replaces
        /// this one and for the next save. networkInterface is the address the
        /// setting stood for when the receiver was made.
        size_t jitterBufferDepth{0};
        std::string networkInterface;
        std::string networkInterfaceSetting;
        /// The origins now announced that have this sink's name and not its
        /// source. SAP repeats itself for as long as the session lasts, so each
        /// is logged once.
        std::set<std::string> strangers;
        /// What it could not follow, and is not tried again for a time.
        struct Refused {
            SDPSession session;
            std::string why;
            SinkFollower::TimePoint at;
            uint64_t localChanges;  ///< how many there had been then
        };
        std::vector<Refused> refused;
        SinkFollower follower;
        SinkAudio audio() const { return receiver ? receiver->audio() : SinkAudio{}; }
    };

    /// Tells of who else announces the name of this sink, once.
    static void logStrangers(ManagedStream& managed,
                             const std::vector<AnnouncedSession>& announced);

    /// Moves the sink to the first of what its follower gives that can be
    /// played. False when it stays. Called with streamsMutex_ held.
    bool followSender(const StreamID& id, ManagedStream& managed, SinkFollower::TimePoint now);

    /// Points `managed` at what `sdp` describes, as repointReceiveStream()
    /// says. Gives why not, with the stream as it was, and nothing when it was
    /// done. Called with streamsMutex_ held; who calls it reports the change
    /// and saves once it is let go.
    std::optional<std::string> moveReceiver(const StreamID& id, ManagedStream& managed,
                                            SDPSession sdp);

    /// Gives `managed` a receiver or transmitter for `sdp` in place of the one
    /// it has. What it says went wrong, with the old one running again if that
    /// was possible, or nothing. With streamsMutex_ held.
    std::string replaceEngine(ManagedStream& managed, const SDPSession& sdp,
                              const std::string& interfaceIP);

    /// Adds a stream that has its session and its direction, with an id made
    /// here, and then lets `lock` go to say so and save. Null when refused.
    StreamID addNew(ManagedStream managed, const ChannelMapping& mapping,
                    std::unique_lock<std::mutex>& lock, std::string* errorOut);

    /// The one way into streams_: gives `managed`, whose mapping has its id,
    /// its channels and its receiver or transmitter, starts it if that is due
    /// and counts it. Why not, with nothing left behind, or nothing. With
    /// streamsMutex_ held; who calls it settles the clocks and reports it.
    std::string insertStream(ManagedStream managed);

    /// Loads one entry of the settings file. Why not, or nothing. With
    /// streamsMutex_ held.
    std::string loadSavedStream(const SavedStream& entry);

    /// Logs why a stream was not added and hands it on.
    static StreamID refused(const SDPSession& sdp, const std::string& why, std::string* errorOut);

    // Validation helpers
    /// canAddStream(), or with `inPlaceOf` whether that stream could be
    /// this one instead: with the same channels, so nothing that counts
    /// channels is asked again, and next to the clocks of the others only.
    /// With `inPlaceOf`, called with streamsMutex_ held.
    bool canCarry(const SDPSession& sdp, bool isTransmit, std::string* errorOut,
                  const StreamID* inPlaceOf) const;
    bool validateSampleRate(const SDPSession& sdp, std::string* errorOut) const;
    bool validateChannelAvailability(uint16_t numChannels, std::string* errorOut) const;
    /// The channel count and the packet time have to fit in one Ethernet
    /// frame together (NetworkEngine/RTP/PacketBudget.h). Checked before any
    /// socket opens, in both directions: RTPReceiver drops a packet over
    /// the frame size, so a stream that cannot be sent whole is one nobody
    /// could receive either.
    bool validatePacketBudget(const SDPSession& sdp, std::string* errorOut) const;
    bool validateNetworkConfig(const SDPSession& sdp, std::string* errorOut) const;

    /// The name a stream goes by here: its session's, or where it listens when
    /// the session has none ("s= ", RFC 4566 sec 5.3). Streams are looked up,
    /// listed and given their NMOS ids by name, and one shared by two of them
    /// would remove or re-point the wrong one, so a name made up here gets a
    /// number when it is taken: a stream keeps its own after it is re-pointed.
    /// Called with streamsMutex_ held.
    std::string nameFor(const SDPSession& sdp) const;

    // Stream creation helpers
    std::unique_ptr<RTPReceiver> createReceiver(
        const SDPSession& sdp,
        const ChannelMapping& mapping,
        size_t jitterBufferDepth = 0,
        const std::string& networkInterface = ""
    );  // playout delay comes from the driver-wide setting, read inside

    std::unique_ptr<RTPTransmitter> createTransmitter(
        const SDPSession& sdp,
        const ChannelMapping& mapping,
        const std::string& networkInterface = "",
        uint16_t sourcePort = 0
    );  // dscp comes from the active profile, read inside

    // Callback invocation
    void notifyStreamAdded(const StreamInfo& info);
    void notifyStreamRemoved(const StreamInfo& info);
    void notifyStreamStatusChanged(const StreamInfo& info);

    /// Starts the PTP clocks that the streams need, unless PTP is disabled, and
    /// has the locks looked at while a stream waits for one. After a stream
    /// comes or gets another domain, and NOT with streamsMutex_ held: starting
    /// a clock opens sockets, and stopping one joins its threads.
    void settleClocks();

    // StreamInfo::state is set in the next three and in startLockedStreams(),
    // and nowhere else. All of these are called with streamsMutex_ held.

    /// For one that does not run: has it wait if its clock is not locked.
    void askForLock(ManagedStream& managed);

    /// Starts its receiver or transmitter, unless no Core Audio client is
    /// running or it waits for a lock. False when it should have started and
    /// did not.
    bool startIfDue(ManagedStream& managed);

    /// Stops it. One that waits for a lock goes on waiting.
    static void stop(ManagedStream& managed);

    /// Makes its receiver or transmitter, not started.
    void createEngine(ManagedStream& managed);

    /// Starts the streams whose clock has locked by now, on the thread of
    /// lockWatch_. Whether others still wait.
    bool startLockedStreams();

    /// Records the grandmaster the first stream declares; later streams
    /// are checked against it by canAddStream(). A stream declaring none
    /// leaves it untouched.
    void adoptGrandmaster(const std::string& grandmaster);

    /// Clears it once no streams remain. Called with streamsMutex_ held.
    void recomputeActiveGrandmaster();

    /// The first one a stream declares, `except` that one. Called with
    /// streamsMutex_ held.
    std::string grandmasterOfStreams(const StreamID* except = nullptr) const;

    // Configuration helpers
    void autoSaveIfEnabled();
    bool saveAllStreamsInternal();  // Internal version without locking

    // Data members
    DeviceChannelBuffers& inputChannels_;   // RTP receivers write here (Network → Core Audio)
    DeviceChannelBuffers& outputChannels_;  // RTP transmitters read here (Core Audio → Network)
    StreamChannelMapper mapper_;

    // Active compatibility profile. Atomic, not mutex-guarded: canAddStream()
    // reads it both with streamsMutex_ held (via addStream) and without it
    // (via getAddStreamError), so it can't take the lock itself.
    std::atomic<CompatibilityProfileKind> profileKind_{CompatibilityProfileKind::AES67};

    // Running totals for CompatibilityProfile::maxTotalChannels — atomic
    // for the same reason profileKind_ is: canAddStream() must be callable
    // both with streamsMutex_ held (addStream/createTxStream) and without
    // it (getAddStreamError), so it can't take the lock to sum streams_
    // itself. Kept in step by insertStream on success and by
    // removeStream/removeAllStreams on removal — see those for the actual
    // increment/decrement.
    std::atomic<uint32_t> rxChannelsInUse_{0};
    std::atomic<uint32_t> txChannelsInUse_{0};

    // User-configured per-direction channel caps (DeviceChannelSettings.rx/tx,
    // see setUsableChannelCount/setUsableTxChannelCount above). Same atomic
    // reasoning as profileKind_: checked from canAddStream() without the lock.
    // Default 128 = no restriction (every channel usable), matching the
    // driver's behavior before this setting existed.
    std::atomic<uint32_t> usableRxChannelCount_{128};
    std::atomic<uint32_t> usableTxChannelCount_{128};

    // Amplifier-unit selection as a flow-port offset — see
    // setTxFlowPortOffset(). 0 = first (or only) unit, the behavior before
    // the selector existed.
    std::atomic<uint32_t> txFlowPortOffset_{0};

    // Auto sink-follow toggle (see followAnnounced). On
    // by default. Atomic: read on the SAP listener's callback thread, set
    // from control paths.
    std::atomic<bool> autoSinkFollowEnabled_{true};
    /// What followAnnounced() was last given, for a sink that is pointed
    /// somewhere by hand.
    std::vector<AnnouncedSession> announced_;
    /// Counts what may let a refused move work: a setting of this device, or
    /// a stream that went.
    std::atomic<uint64_t> localChanges_{0};
    std::function<std::string(const std::string&)> resolveInterface_{
        NetworkUtils::resolveInterfaceToIP};

    std::atomic<uint32_t> playoutDelaySamples_{0};

    StreamClocks clocks_;
    std::mutex clocksMutex_;   // For what starts and stops them; taken before streamsMutex_

    // Grandmaster of the streams currently open, and whether to police it.
    // Its own mutex rather than streamsMutex_, for the same reason
    // profileKind_ is atomic: canAddStream() is called both with
    // streamsMutex_ held (addStream/createTxStream) and without it
    // (getAddStreamError), so it can't take that lock itself.
    mutable std::mutex refClockMutex_;
    std::string activeGrandmaster_;
    std::atomic<bool> ignoreRefClockMismatch_{false};
    std::map<StreamID, ManagedStream> streams_;
    mutable std::mutex streamsMutex_;

    // Configuration management
    std::unique_ptr<StreamConfigManager> configManager_;
    UnloadedStreams unloaded_;   // Guarded by streamsMutex_
    bool autoSaveEnabled_{true};

    // IO lifecycle state — true when Core Audio IO is active (StartIO/StopIO)
    std::atomic<bool> ioActive_{false};

    // Device state
    std::atomic<double> currentDeviceSampleRate_{48000.0};

    // Callbacks. They are set while streams that were loaded may start already.
    std::mutex callbacksMutex_;
    StreamCallback streamAddedCallback_;
    StreamCallback streamRemovedCallback_;
    StreamCallback streamStatusCallback_;

    // Last: its thread uses the others.
    RepeatingTask lockWatch_;
};

} // namespace AES67
