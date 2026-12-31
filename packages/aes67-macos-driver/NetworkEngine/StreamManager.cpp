//
// StreamManager.cpp
// AES67 macOS Driver - Build #9
// Unified management of all AES67 streams with validation
//

#include "StreamManager.h"
#include "NetworkEngine/NetworkUtils.h"
#include "NetworkEngine/RTP/PacketBudget.h"
#include "NetworkEngine/SinkFollow.h"
#include "NetworkEngine/TxSession.h"
#include "NetworkEngine/Discovery/SDPFetcher.h"
#include "Driver/DebugLog.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <set>

namespace AES67 {

namespace {

class HostClocks : public DomainClocks {
public:
    void start(int domain, PTPRoleConstraint role) override {
        clocks_.getClockForDomain(domain, role);   // creates it as well
    }
    void stop(int domain) override { clocks_.removeClock(domain); }
    PTPDiagnostics diagnostics(int domain) const override { return clocks_.getDiagnostics(domain); }
    void setEnabled(bool enabled) override { clocks_.setPTPEnabled(enabled); }
    std::optional<uint64_t> lockedTime(int domain) const override {
        return clocks_.getLockedTimeForDomain(domain);
    }

private:
    PTPClockManager& clocks_ = PTPClockManager::getInstance();
};

DomainClocks& clocksOfThisHost() {
    static HostClocks clocks;
    return clocks;
}

/// The version a session is announced with: the count of its own changes plus
/// the time its grandmaster last changed. Both only grow, so the sum does, and
/// it moves whenever either changes (RFC 4566 sec 5.2). The count is kept
/// apart: it is not a time, and the time is not a count.
uint64_t announcedSessionVersion(uint64_t changes, uint64_t grandmasterSince) {
    return changes + grandmasterSince;
}

} // namespace

StreamManager::StreamManager(DeviceChannelBuffers& inputChannels, DeviceChannelBuffers& outputChannels)
    : StreamManager(inputChannels, outputChannels, clocksOfThisHost())
{
}

StreamManager::StreamManager(DeviceChannelBuffers& inputChannels, DeviceChannelBuffers& outputChannels,
                             DomainClocks& clocks, std::unique_ptr<StreamConfigManager> saved,
                             std::chrono::milliseconds lockCheckInterval)
    : inputChannels_(inputChannels)
    , outputChannels_(outputChannels)
    , clocks_(clocks)
    , configManager_(std::move(saved))
    , lockWatch_([this] { return startLockedStreams(); }, lockCheckInterval)
{
}

PTPDiagnostics StreamManager::getPTPDiagnostics(int domain) {
    // Reports whatever is actually running — which, unless setPTPEnabled(true)
    // has been called, is nothing, and the disconnected defaults are the
    // honest answer. This manager holds no clock of its own: there is one for
    // each domain of this host, because several streams on the same domain
    // must share one clock rather than each starting its own.
    return clocks_.diagnostics(domain);
}

void StreamManager::setPTPEnabled(bool enabled) {
    {
        const std::lock_guard<std::mutex> settling(clocksMutex_);
        clocks_.setEnabled(enabled);
    }
    // Clocks for the domains already in use, so enabling PTP after streams
    // exist behaves the same as enabling it before.
    settleClocks();
    AES67_LOGF("StreamManager: PTP %s", enabled ? "enabled" : "disabled");
}

void StreamManager::settleClocks() {
    // One at a time: StreamClocks::need() asks for that.
    const std::lock_guard<std::mutex> settling(clocksMutex_);
    std::set<int> domains;
    bool waiting = false;
    {
        const std::lock_guard<std::mutex> lock(streamsMutex_);
        for (const auto& [id, managed] : streams_) {
            domains.insert(managed.sdp.ptpDomain);
            waiting = waiting || managed.info.state == StreamState::WaitingForLock;
        }
    }
    const auto role = CompatibilityProfile::forKind(profileKind_.load(std::memory_order_relaxed)).ptpRole;
    clocks_.need(domains, role);
    if (waiting) lockWatch_.wake();
}

void StreamManager::askForLock(ManagedStream& managed) {
    if (clocks_.admits(managed.sdp.ptpDomain)) {
        managed.info.state = StreamState::Idle;
        return;
    }
    managed.info.state = StreamState::WaitingForLock;
    AES67_LOGF("StreamManager: '%s' waits for the PTP clock of domain %d to lock",
               managed.sdp.sessionName.c_str(), managed.sdp.ptpDomain);
}

bool StreamManager::startIfDue(ManagedStream& managed) {
    if (managed.info.state == StreamState::WaitingForLock) return true;
    if (!ioActive_.load()) {
        managed.info.state = StreamState::Idle;
        return true;
    }
    const bool runs = managed.isTransmit ? managed.transmitter->start() : managed.receiver->start();
    managed.info.state = runs ? StreamState::Running : StreamState::Failed;
    return runs;
}

void StreamManager::stop(ManagedStream& managed) {
    if (managed.receiver) managed.receiver->stop();
    if (managed.transmitter) managed.transmitter->stop();
    if (managed.info.state != StreamState::WaitingForLock) managed.info.state = StreamState::Idle;
}

void StreamManager::createEngine(ManagedStream& managed) {
    // Both end in make_unique and either return an object or throw, so there is
    // no null to test for.
    if (managed.isTransmit) {
        managed.transmitter = createTransmitter(managed.sdp, managed.mapping,
                                                managed.networkInterface, managed.sourcePort);
    } else {
        managed.receiver = createReceiver(managed.sdp, managed.mapping, managed.jitterBufferDepth,
                                          managed.networkInterface);
    }
}

bool StreamManager::startLockedStreams() {
    bool waiting = false;
    // Nobody above this catches: it is the body of a thread.
    try {
        std::vector<StreamInfo> started;
        {
            std::lock_guard<std::mutex> lock(streamsMutex_);
            for (auto& [id, managed] : streams_) {
                if (managed.info.state != StreamState::WaitingForLock) continue;
                if (!clocks_.admits(managed.sdp.ptpDomain)) {
                    waiting = true;
                    continue;
                }
                managed.info.state = StreamState::Idle;
                startIfDue(managed);
                const StreamState state = managed.info.state;
                AES67_LOGF("StreamManager: the PTP clock of domain %d has locked; '%s' %s",
                           managed.sdp.ptpDomain, managed.sdp.sessionName.c_str(),
                           state == StreamState::Running ? "starts"
                           : state == StreamState::Idle  ? "starts when the audio does"
                               : "could not start, and is silent until audio restarts");
                started.push_back(managed.info);
            }
        }
        for (const StreamInfo& info : started) notifyStreamStatusChanged(info);   // see addNew
    } catch (const std::exception& e) {
        AES67_LOGF("StreamManager: looking at the streams that wait threw: %s", e.what());
        return true;
    }
    return waiting;
}

StreamManager::~StreamManager() {
    // Its thread uses everything below.
    stopLockWatch();

    // The callbacks go first, before removeAllStreams() below raises one per
    // open stream. They are owned by whoever registered them -- AES67Device,
    // whose lambda reaches nodeRouter_ and nmosSyncMutex_, both declared after
    // streamManager_ and therefore already destroyed by the time this runs:
    // `if (nodeRouter_)` still passes, because ~unique_ptr does not null its
    // pointer, so touch() took a mutex in freed memory and requestNMOSSync()
    // locked a destroyed std::mutex. Every teardown with a stream still open.
    // An object being destroyed has nothing useful to tell an observer, and
    // the try/catch below catches exceptions, not a use-after-free.
    setStreamAddedCallback(nullptr);
    setStreamRemovedCallback(nullptr);
    setStreamStatusCallback(nullptr);

    // removeAllStreams() joins threads, closes sockets and touches containers,
    // any of which can throw. Letting that out of a destructor during unwinding
    // is std::terminate, and this one runs at driver teardown, where an
    // exception is already plausible.
    try {
        removeAllStreams();
        const std::lock_guard<std::mutex> settling(clocksMutex_);
        clocks_.stopAll();
    } catch (const std::exception& e) {
        AES67_LOGF("StreamManager: teardown threw: %s", e.what());
    } catch (...) {
        AES67_LOG("StreamManager: teardown threw a non-standard exception");
    }
}

//
// Stream Management - RX
//

namespace {

/// What a stream's description says about it, for whoever lists the streams.
void describe(StreamInfo& info, const SDPSession& sdp) {
    info.name = sdp.sessionName;
    info.description = sdp.sessionInfo;

    // Network addresses
    info.source.ip = sdp.sourceAddress;
    info.source.port = sdp.port;
    info.multicast.ip = sdp.connectionAddress;
    info.multicast.port = sdp.port;
    info.multicast.ttl = sdp.ttl;

    // Audio format
    if (sdp.encoding == "L16") {
        info.encoding = AudioEncoding::L16;
    } else if (sdp.encoding == "L24") {
        info.encoding = AudioEncoding::L24;
    } else {
        info.encoding = AudioEncoding::Unknown;
    }

    info.sampleRate = sdp.sampleRate;
    info.numChannels = sdp.numChannels;
    info.payloadType = sdp.payloadType;

    // Timing
    info.ptime = sdp.ptimeUs;  // StreamInfo::ptime is microseconds
    info.framecount = sdp.framecount;

    // PTP
    info.ptp.domain = sdp.ptpDomain;
}

/// Whether two descriptions are, to whoever added them, one stream.
bool isSameStream(const SDPSession& a, const SDPSession& b) {
    return a.label() == b.label() && a.connectionAddress == b.connectionAddress &&
           a.port == b.port && a.encoding == b.encoding && a.sampleRate == b.sampleRate &&
           a.numChannels == b.numChannels;
}

} // namespace

StreamID StreamManager::addStream(const SDPSession& sdp, std::string* errorOut) {
    // Auto-create channel mapping
    auto optMapping = mapper_.createDefaultMapping(sdp);
    if (!optMapping) {
        return refused(sdp, "no " + std::to_string(sdp.numChannels) + " free device channels in a row",
                       errorOut);
    }

    return addStream(sdp, *optMapping, errorOut);
}

StreamID StreamManager::refused(const SDPSession& sdp, const std::string& why,
                                std::string* errorOut) {
    AES67_LOGF("StreamManager: '%s' (%s:%u) not added: %s", sdp.sessionName.c_str(),
               sdp.connectionAddress.c_str(), sdp.port, why.c_str());
    if (errorOut) *errorOut = why;
    return StreamID::null();
}

std::string StreamManager::insertStream(ManagedStream managed) {
    const StreamID id = managed.mapping.streamID;
    if (streams_.count(id) != 0) return "another stream has its id";

    createEngine(managed);
    if (!mapper_.addMapping(managed.mapping)) {
        return "its device channels are taken or do not exist";
    }

    // It starts now only if a Core Audio client has called StartIO and no lock
    // is waited for. Otherwise setIOActive(true) or startLockedStreams() does it.
    askForLock(managed);
    if (!startIfDue(managed)) {
        mapper_.removeMapping(id);
        return "it could not open its socket";
    }

    managed.info.id = id;
    describe(managed.info, managed.sdp);
    managed.info.startTime = std::chrono::steady_clock::now();

    // Counted toward the direction it is, which removeStream() takes it from:
    // a sender counted as a receiver wrapped the other counter below zero.
    (managed.isTransmit ? txChannelsInUse_ : rxChannelsInUse_)
        .fetch_add(managed.sdp.numChannels, std::memory_order_relaxed);
    adoptGrandmaster(managed.sdp.ptpMasterMAC);
    streams_.emplace(id, std::move(managed));
    return "";
}

std::string StreamManager::nameFor(const SDPSession& sdp) const {
    if (sdp.isNamed()) return sdp.label();

    std::string name = madeUpName(sdp);
    const auto isTaken = [this, &name] {
        return std::any_of(streams_.begin(), streams_.end(),
                           [&name](const auto& entry) { return entry.second.info.name == name; });
    };
    for (int number = 2; isTaken(); ++number) name = madeUpName(sdp, number);
    return name;
}

StreamID StreamManager::addStream(const SDPSession& session, const ChannelMapping& mapping,
                                  std::string* errorOut) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    ManagedStream managed;
    managed.sdp = session;
    managed.sdp.sessionName = nameFor(session);
    return addNew(std::move(managed), mapping, lock, errorOut);
}

std::string StreamManager::admit(ManagedStream managed, std::vector<StreamInfo>& admitted) {
    std::string error;
    if (!canAddStream(managed.sdp, managed.isTransmit, &error)) return error;
    const StreamID id = managed.mapping.streamID;
    error = insertStream(std::move(managed));
    if (error.empty()) admitted.push_back(streams_.at(id).info);
    return error;
}

void StreamManager::announceAdded(std::unique_lock<std::mutex>& lock,
                                  const std::vector<StreamInfo>& added) {
    // Let the lock go BEFORE calling out. A callback runs somebody else's code
    // — the Manager app's, the IS-05 patcher's — and any of it that asks this
    // object a question deadlocks on a mutex that is not recursive
    // (2026-09-04 audit).
    lock.unlock();
    settleClocks();
    for (const StreamInfo& info : added) notifyStreamAdded(info);
}

void StreamManager::retryUnloaded() {
    std::unique_lock<std::mutex> lock(streamsMutex_);
    const std::vector<UnloadedStream> kept = unloaded_.all();
    if (kept.empty()) return;

    unloaded_.clear();
    std::vector<StreamInfo> loaded;
    for (const UnloadedStream& stream : kept) {
        const std::string why =
            loadSavedStream(StreamConfigManager::entryFromJSON(stream.text), loaded);
        if (why.empty()) {
            AES67_LOGF("StreamManager: saved stream '%s' loaded now", stream.name.c_str());
        } else {
            unloaded_.keep(stream.text, why);
        }
    }
    announceAdded(lock, loaded);
}

StreamID StreamManager::addNew(ManagedStream managed, const ChannelMapping& mapping,
                               std::unique_lock<std::mutex>& lock, std::string* errorOut) {
    const SDPSession sdp = managed.sdp;

    // A stopped sender started again with its mapping takes back the channels
    // that were reserved for it. They go back to it if it is refused.
    const StreamID reservedId = mapping.streamID;
    std::optional<ChannelMapping> reservation;
    if (reserved_.count(reservedId) != 0) {
        reservation = mapper_.getMapping(reservedId);
        mapper_.removeMapping(reservedId);
        reserved_.erase(reservedId);
    }

    // Create complete mapping with stream ID
    const StreamID id = StreamID::generate();
    managed.mapping = mapping;
    managed.mapping.streamID = id;
    managed.mapping.streamName = sdp.sessionName;
    managed.mapping.streamChannelCount = sdp.numChannels;
    managed.mapping.deviceChannelCount = sdp.numChannels;

    const bool isTransmit = managed.isTransmit;
    std::vector<StreamInfo> added;
    const std::string error = admit(std::move(managed), added);
    if (!error.empty()) {
        if (reservation) {
            mapper_.addMapping(*reservation);
            reserved_.insert(reservedId);
        }
        return refused(sdp, error, errorOut);
    }

    // One refused at the start and now added by hand: kept as well, it would be
    // in the file twice, and once more after every start.
    unloaded_.forgetIf([&](const UnloadedStream& kept) {
        const SavedStream entry = StreamConfigManager::entryFromJSON(kept.text);
        return entry.config && entry.config->isTransmit == isTransmit &&
               isSameStream(entry.config->sdp, sdp);
    });

    // The disk too is touched with the lock gone: writing the file under it only
    // added latency to every caller.
    announceAdded(lock, added);
    autoSaveIfEnabled();

    return id;
}

StreamID StreamManager::importSDPURL(const std::string& url, std::string* errorOut) {
    const SDPFetchResult fetched = SDPFetcher::fetch(url);
    if (!fetched.ok()) {
        if (errorOut) *errorOut = fetched.error;
        return StreamID::null();
    }

    std::string refusal;
    auto sdpSession = SDPParser::parseString(fetched.text, &refusal);
    if (!sdpSession) {
        if (errorOut) {
            *errorOut = "what " + url + " returned is not a session description: " + refusal;
        }
        return StreamID::null();
    }

    return addStream(*sdpSession, errorOut);
}

bool StreamManager::removeStream(const StreamID& id, Removal removal) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    auto it = streams_.find(id);
    if (it == streams_.end()) {
        // A stopped sender's channels: they are released only for good.
        if (reserved_.count(id) != 0) {
            if (removal == Removal::ForGood) {
                mapper_.removeMapping(id);
                reserved_.erase(id);
                lock.unlock();
                retryUnloaded();
                autoSaveIfEnabled();
            }
            return true;
        }
        // One that is only in the settings file is removed from there.
        if (!unloaded_.forget(id)) return false;
        lock.unlock();
        autoSaveIfEnabled();
        return true;
    }

    // Save info for callback before deletion
    StreamInfo info = it->second.info;

    // Stop receiver/transmitter
    stop(it->second);

    // Remove from mapper, or keep its channels reserved for the restart
    if (removal == Removal::ForGood) {
        mapper_.removeMapping(id);
    } else {
        reserved_.insert(id);
    }

    // Keep the running totals in step with what's actually still open.
    (it->second.isTransmit ? txChannelsInUse_ : rxChannelsInUse_)
        .fetch_sub(it->second.sdp.numChannels, std::memory_order_relaxed);

    // Remove from map
    streams_.erase(it);

    // With nothing running there's no clock to agree with any more, so the
    // next stream — whatever grandmaster it names — sets the new one.
    recomputeActiveGrandmaster();

    lock.unlock();   // see addNew: callbacks and disk go outside the lock

    notifyStreamRemoved(info);
    // Its channels and its clock are no longer in the way of a saved one,
    // unless it is coming back for them.
    if (removal == Removal::ForGood) retryUnloaded();
    autoSaveIfEnabled();

    return true;
}

void StreamManager::removeAllStreams() {
    std::vector<StreamInfo> removed;
    {
        std::lock_guard<std::mutex> lock(streamsMutex_);

        // Stop all streams
        removed.reserve(streams_.size());
        for (auto& pair : streams_) {
            stop(pair.second);
            removed.push_back(pair.second.info);
        }

        streams_.clear();
        reserved_.clear();
        mapper_.clearAll();
        rxChannelsInUse_.store(0, std::memory_order_relaxed);
        txChannelsInUse_.store(0, std::memory_order_relaxed);
        recomputeActiveGrandmaster();
    }

    // Outside the lock, as everywhere else a callback is raised.
    for (const StreamInfo& info : removed) {
        notifyStreamRemoved(info);
    }
}

//
// Stream Management - TX
//

StreamID StreamManager::createTxStream(
    const std::string& name,
    const std::string& multicastIP,
    uint16_t port,
    uint16_t numChannels,
    const ChannelMapping& mapping,
    uint16_t sourcePort,
    int dscp,
    std::string* errorOut
) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    ManagedStream managed;
    managed.sdp = announcedTxSession(name, multicastIP, port, numChannels,
                                     currentDeviceSampleRate_.load(), dscp);
    managed.isTransmit = true;
    managed.sourcePort = sourcePort;
    return addNew(std::move(managed), mapping, lock, errorOut);
}

namespace {

/// Advances a dotted-quad's last octet by `offset`. Returns false if the
/// result would exceed 255 (or the input isn't a dotted quad) — callers
/// must not silently wrap into a different /24.
bool advanceLastOctet(const std::string& ip, unsigned offset, std::string& out) {
    const size_t lastDot = ip.find_last_of('.');
    if (lastDot == std::string::npos || lastDot + 1 >= ip.size()) return false;

    const std::string prefix = ip.substr(0, lastDot + 1);
    const std::string lastPart = ip.substr(lastDot + 1);
    if (lastPart.empty() ||
        lastPart.find_first_not_of("0123456789") != std::string::npos) {
        return false;
    }

    // strtoul rather than std::stoul: the digits are validated above but not
    // their number, and a long-enough run of them made std::stoul throw
    // out_of_range — inside coreaudiod, where an escaped exception takes the
    // audio daemon with it (2026-09-04 audit).
    if (lastPart.size() > 3) return false;
    const unsigned long base = std::strtoul(lastPart.c_str(), nullptr, 10);
    if (base > 255) return false;
    const unsigned long advanced = base + offset;
    if (advanced > 255) return false;

    out = prefix + std::to_string(advanced);
    return true;
}

} // namespace

std::vector<StreamID> StreamManager::createTxStreamFlows(
    const std::string& baseName,
    const std::string& baseMulticastIP,
    uint16_t port,
    uint16_t numChannels,
    const ChannelMapping& mapping,
    int dscp
) {
    // Note: deliberately NOT holding streamsMutex_ here — createTxStream()
    // and removeStream() below each take it themselves.

    std::vector<StreamID> created;
    if (numChannels == 0) return created;

    // See CompatibilityProfile::useFixedMulticastWithPerFlowSourcePort's
    // doc comment: true for the Dolby DMA profile's real Atmos Connect
    // wire scheme (one multicast address, fixed destination port, source
    // port stepped per flow); false is every other profile's AES67/Dante
    // convention (multicast address stepped per flow, fixed port).
    const auto profile = CompatibilityProfile::forKind(profileKind_.load(std::memory_order_relaxed));
    const bool dolbyScheme = profile.useFixedMulticastWithPerFlowSourcePort;

    // Which unit in the chain we're feeding, as a flow-port offset. Only
    // the Dolby scheme distinguishes units by source port, so this is
    // deliberately not applied to the address-stepping scheme — there it
    // would silently mean nothing.
    const unsigned unitOffset = dolbyScheme
        ? txFlowPortOffset_.load(std::memory_order_relaxed)
        : 0u;

    // A flow is as wide as one frame allows at the rate createTxStream()
    // will send at -- L24, 1 ms, the device's sample rate -- and no wider
    // than the profile permits. AES67 and Dante say 8; the byte budget says
    // 10 at 48 kHz and 5 at 96 kHz, where eight channels of L24 at 1 ms are
    // 2316 bytes and used to leave here as an IP-fragmented packet that
    // RTPReceiver::validatePacket() drops on arrival.
    const uint32_t framesAtOneMs = PacketBudget::framesPerPacket(
        static_cast<uint32_t>(currentDeviceSampleRate_.load()), 1000, 0);
    const uint16_t budgetPerFlow = PacketBudget::maxChannelsPerPacket(
        PacketBudget::bytesPerSample("L24"), framesAtOneMs);
    const uint16_t kPerFlow = std::max<uint16_t>(1, std::min<uint16_t>({
        StreamChannelMapper::kMaxChannelsPerFlow, profile.maxChannelsPerFlow, budgetPerFlow}));
    const unsigned flowCount = (numChannels + kPerFlow - 1) / kPerFlow;

    for (unsigned flow = 0; flow < flowCount; ++flow) {
        std::string flowIP = baseMulticastIP;
        uint16_t flowSourcePort = 0;

        if (dolbyScheme) {
            // Fixed address, fixed destination port (both == baseMulticastIP/
            // port for every flow, set above/below); only the source port
            // steps, matching the DMA's own documented defaults (6517 fixed
            // destination, 6518/6519/6520/... source) when the caller passes
            // 6517 as `port`. unitOffset shifts the whole walk to the
            // selected amplifier unit's own channel group — see
            // setTxFlowPortOffset().
            const unsigned candidate = static_cast<unsigned>(port) + 1 + unitOffset + flow;
            if (candidate > 0xFFFF) {
                AES67_LOGF("StreamManager::createTxStreamFlows: '%s' needs %u flows but "
                           "source port %u + 1 + %u (unit offset) + %u overruns 65535 "
                           "— rolling back",
                           baseName.c_str(), flowCount, port, unitOffset, flow);
                for (const auto& id : created) removeStream(id);
                return {};
            }
            flowSourcePort = static_cast<uint16_t>(candidate);
        } else if (!advanceLastOctet(baseMulticastIP, flow, flowIP)) {
            AES67_LOGF("StreamManager::createTxStreamFlows: '%s' needs %u flows but "
                       "%s + %u overruns the subnet — rolling back",
                       baseName.c_str(), flowCount, baseMulticastIP.c_str(), flow);
            for (const auto& id : created) removeStream(id);
            return {};
        }

        // Last flow carries the remainder, which may be fewer than a full flow.
        const uint16_t remaining = numChannels - static_cast<uint16_t>(flow * kPerFlow);
        const uint16_t flowChannels = std::min<uint16_t>(remaining, kPerFlow);

        ChannelMapping flowMapping = mapping;
        flowMapping.deviceChannelStart =
            static_cast<uint16_t>(mapping.deviceChannelStart + flow * kPerFlow);
        flowMapping.streamChannelCount = flowChannels;
        flowMapping.deviceChannelCount = flowChannels;
        flowMapping.routes.clear();  // sequential within the flow; routes set
                                     // for the whole group name channels this
                                     // flow does not have

        const std::string flowName = (flowCount == 1)
            ? baseName
            : baseName + " (flow " + std::to_string(flow + 1) +
              "/" + std::to_string(flowCount) + ")";

        const StreamID id = createTxStream(flowName, flowIP, port, flowChannels, flowMapping, flowSourcePort, dscp);
        if (id.isNull()) {
            AES67_LOGF("StreamManager::createTxStreamFlows: flow %u/%u of '%s' failed "
                       "— rolling back %zu already created",
                       flow + 1, flowCount, baseName.c_str(), created.size());
            for (const auto& previous : created) removeStream(previous);
            return {};
        }
        created.push_back(id);
    }

    AES67_LOGF("StreamManager::createTxStreamFlows: '%s' created as %u flow(s) of up to %u channels",
               baseName.c_str(), flowCount, kPerFlow);
    return created;
}

//
// Channel Mapping
//

bool StreamManager::updateMapping(const StreamID& id, const ChannelMapping& newMapping) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    auto it = streams_.find(id);
    if (it == streams_.end()) {
        return false;
    }

    ManagedStream& managed = it->second;
    ChannelMapping completeMapping = newMapping;
    completeMapping.streamID = id;
    completeMapping.streamName = managed.mapping.streamName;
    completeMapping.streamChannelCount = managed.sdp.numChannels;

    const std::vector<int> held = managed.mapping.deviceChannels();

    // Whatever refuses it does so before anything has changed.
    if (!mappingFitsDevice(completeMapping, managed.sdp.numChannels) ||
        !mapper_.updateMapping(completeMapping)) {
        return false;
    }

    // One that cannot start again has its new mapping all the same, and its
    // state says that it failed.
    stop(managed);
    if (managed.receiver) managed.receiver->setMapping(completeMapping);
    if (managed.transmitter) managed.transmitter->setMapping(completeMapping);
    managed.mapping = completeMapping;
    startIfDue(managed);

    const StreamInfo changed = managed.info;
    lock.unlock();   // see addNew

    notifyStreamStatusChanged(changed);
    // Only for channels it let go; a stopped sender's stay reserved.
    const bool freed = std::any_of(held.begin(), held.end(), [&](int channel) {
        return !completeMapping.containsDeviceChannel(channel);
    });
    if (freed) retryUnloaded();
    autoSaveIfEnabled();

    return true;
}

std::optional<ChannelMapping> StreamManager::getMapping(const StreamID& id) const {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    return mapper_.getMapping(id);
}

std::vector<ChannelMapping> StreamManager::getAllMappings() const {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    return mapper_.getAllMappings();
}

//
// Query
//

std::vector<StreamInfo> StreamManager::getActiveStreams() const {
    std::lock_guard<std::mutex> lock(streamsMutex_);

    std::vector<StreamInfo> streams;
    streams.reserve(streams_.size());
    for (const auto& pair : streams_) streams.push_back(pair.second.info);
    return streams;
}

std::vector<SDPSession> StreamManager::getTransmitSessions() {
    // The full SDP of every TX stream — what SAP announcement broadcasts so
    // other AES67 gear can discover and subscribe to what this driver
    // sends. RX streams are not announced: they are things this driver
    // receives, not sources it offers.
    std::vector<SDPSession> sessions;
    for (auto& stream : getTransmitStreams()) {
        // Which clock the timestamps count by (RFC 7273 sec 4), and with it a
        // later version of the session (RFC 4566 sec 5.2). Said here and not
        // kept in the stream, which would be saved with a grandmaster that may
        // be gone, and compared by it with the streams that are received.
        SDPSession& session = stream.second;
        clocks_.refresh(session.ptpDomain);
        const FollowedGrandmaster followed = clocks_.followed(session.ptpDomain);
        if (!followed.identity.empty()) session.ptpMasterMAC = followed.identity;
        session.sessionVersion = announcedSessionVersion(session.sessionVersion, followed.since);
        sessions.push_back(std::move(session));
    }
    return sessions;
}

std::vector<std::pair<StreamID, SDPSession>> StreamManager::getTransmitStreams() const {
    return streamsThat(/*transmit=*/true);
}

std::vector<SDPSession> StreamManager::getReceiveSessions() const {
    std::vector<SDPSession> sessions;
    for (auto& stream : getReceiveStreams()) sessions.push_back(std::move(stream.second));
    return sessions;
}

std::vector<std::pair<StreamID, SDPSession>> StreamManager::getReceiveStreams() const {
    return streamsThat(/*transmit=*/false);
}

std::vector<std::pair<StreamID, SDPSession>> StreamManager::streamsThat(bool transmit) const {
    std::lock_guard<std::mutex> lock(streamsMutex_);

    std::vector<std::pair<StreamID, SDPSession>> found;
    for (const auto& pair : streams_) {
        if (pair.second.isTransmit == transmit) found.emplace_back(pair.first, pair.second.sdp);
    }
    return found;
}

void StreamManager::setAutoSinkFollow(bool enabled) {
    autoSinkFollowEnabled_.store(enabled, std::memory_order_relaxed);
}


size_t StreamManager::updateReceiveStreamsFromAnnouncement(const SDPSession& announced) {
    if (!autoSinkFollowEnabled_.load(std::memory_order_relaxed)) return 0;

    // Matched and moved under one lock: a controller's patch in between would
    // be undone by what was decided before it.
    std::vector<StreamInfo> moved;
    {
        std::lock_guard<std::mutex> lock(streamsMutex_);
        for (auto& pair : streams_) {
            ManagedStream& s = pair.second;
            if (s.isTransmit) continue; // only receive sinks follow

            const SinkFollowDecision d = evaluateSinkFollow(s.sdp, announced);
            if (d == SinkFollowDecision::OtherOrigin &&
                s.refusedOrigin != announced.originAddress) {
                s.refusedOrigin = announced.originAddress;
                AES67_LOGF("StreamManager: '%s' is announced by %s and sink '%s' "
                           "follows the one of %s; not re-pointed",
                           announced.sessionName.c_str(), announced.originAddress.c_str(),
                           s.sdp.sessionName.c_str(), s.sdp.originAddress.c_str());
            }
            if (d != SinkFollowDecision::Follow) continue;
            const std::string why = moveReceiver(pair.first, s, asFollowedBy(s.sdp, announced));
            if (why.empty()) {
                moved.push_back(s.info);
            } else if (s.refusedMove != why) {
                // SAP repeats itself, so each reason is logged once.
                AES67_LOGF("StreamManager: '%s' not re-pointed: %s", s.sdp.sessionName.c_str(),
                           why.c_str());
                s.refusedMove = why;
            }
        }
    }

    if (!moved.empty()) settleClocks();
    for (const StreamInfo& info : moved) notifyStreamStatusChanged(info);   // see addNew
    if (!moved.empty()) autoSaveIfEnabled();
    return moved.size();
}

bool StreamManager::repointReceiveStream(const StreamID& id, const SDPSession& wanted) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    const auto it = streams_.find(id);
    if (it == streams_.end() || it->second.isTransmit) return false;
    const std::string why = moveReceiver(id, it->second, wanted);
    if (!why.empty()) {
        // A controller asked, so it is logged every time.
        AES67_LOGF("StreamManager: '%s' not re-pointed: %s", it->second.sdp.sessionName.c_str(),
                   why.c_str());
        return false;
    }

    const StreamInfo changed = it->second.info;
    lock.unlock();   // see addNew

    settleClocks();
    notifyStreamStatusChanged(changed);
    autoSaveIfEnabled();
    return true;
}

bool StreamManager::repointTransmitStream(const StreamID& id, const std::string& address,
                                          uint16_t port, std::string* errorOut) {
    std::unique_lock<std::mutex> lock(streamsMutex_);
    const auto refuse = [&](const std::string& why) {
        AES67_LOGF("StreamManager: sender not re-addressed to %s:%u: %s", address.c_str(), port,
                   why.c_str());
        if (errorOut) *errorOut = why;
        return false;
    };

    const auto it = streams_.find(id);
    if (it == streams_.end() || !it->second.isTransmit) return refuse("there is no such sender");
    ManagedStream& managed = it->second;

    SDPSession sdp = managed.sdp;
    sdp.setDestination(address);
    sdp.port = port;
    if (sameTransport(managed.sdp, sdp)) return true;
    ++sdp.sessionVersion;  // the same session, changed (RFC 4566 sec 5.2)

    std::string error;
    if (!canTakePlaceOf(id, sdp, /*isTransmit=*/true, &error)) return refuse(error);
    error = replaceEngine(managed, sdp, managed.networkInterface);
    if (!error.empty()) return refuse(error);

    const StreamInfo changed = managed.info;
    lock.unlock();   // see addNew

    AES67_LOGF("StreamManager: sender '%s' re-addressed to %s:%u", changed.name.c_str(),
               address.c_str(), port);
    notifyStreamStatusChanged(changed);
    autoSaveIfEnabled();
    return true;
}

std::string StreamManager::replaceEngine(ManagedStream& managed, const SDPSession& sdp,
                                         const std::string& interfaceIP) {
    ManagedStream next;
    next.sdp = sdp;
    next.mapping = managed.mapping;
    next.info = managed.info;
    next.isTransmit = managed.isTransmit;
    next.sourcePort = managed.sourcePort;
    next.jitterBufferDepth = managed.jitterBufferDepth;
    next.networkInterface = interfaceIP;
    next.networkInterfaceSetting = managed.networkInterfaceSetting;
    createEngine(next);

    // One that has its audio keeps it while it stays on its clock, locked or
    // not; on another it waits, as a new stream does.
    if (managed.info.state == StreamState::WaitingForLock ||
        sdp.ptpDomain != managed.sdp.ptpDomain) {
        askForLock(next);
    }

    // The old one first: a ring has one writer, and a source port one socket.
    stop(managed);
    if (!startIfDue(next)) {
        const bool back = startIfDue(managed);
        return "could not open a socket for " + sdp.connectionAddress + ":" +
               std::to_string(sdp.port) +
               (back ? "; it stays where it was"
                     : ", nor again where it was, so it is silent until audio restarts");
    }
    describe(next.info, sdp);
    managed = std::move(next);
    return "";
}

std::string StreamManager::moveReceiver(const StreamID& id, ManagedStream& managed,
                                        SDPSession sdp) {
    // The sink keeps its name, whoever sends, and remembers the sender's to
    // follow it by.
    if (!sdp.senderName && sdp.sessionName != managed.sdp.sessionName) {
        sdp.senderName = sdp.sessionName;
    }
    sdp.sessionName = managed.sdp.sessionName;

    if (sdp.numChannels != managed.sdp.numChannels) {
        return "it has " + std::to_string(managed.sdp.numChannels) +
               " channels and what it was pointed at has " + std::to_string(sdp.numChannels) +
               " (needs manual re-map)";
    }

    const bool moves = !sameTransport(managed.sdp, sdp);
    const int domainBefore = managed.sdp.ptpDomain;
    const bool changesClock = sdp.ptpDomain != domainBefore;
    std::string error;
    if ((moves || changesClock) && !canTakePlaceOf(id, sdp, /*isTransmit=*/false, &error)) {
        return error;
    }

    // On another clock that lets it, one that has its audio goes on as it is:
    // it takes the same packets.
    const bool waits = managed.info.state == StreamState::WaitingForLock;
    if (moves || (changesClock && (waits || !clocks_.admits(sdp.ptpDomain)))) {
        // The address of the interface, again: it may have another one by now.
        // Only what a file asked for; a stream added here listens on them all.
        std::string interfaceIP = managed.networkInterface;
        if (!interfaceIP.empty()) {
            const std::string& setting = managed.networkInterfaceSetting;
            const std::string now = resolveInterface_(setting == "auto" ? "" : setting);
            if (!now.empty()) interfaceIP = now;
        }

        error = replaceEngine(managed, sdp, interfaceIP);
        if (!error.empty()) return error;
    }
    if (moves) {
        AES67_LOGF("StreamManager: sink '%s' re-pointed to %s:%u (%s %u ch @ %u Hz)",
                   sdp.sessionName.c_str(), sdp.connectionAddress.c_str(), sdp.port,
                   sdp.encoding.c_str(), sdp.numChannels, sdp.sampleRate);
    }
    if (changesClock) {
        AES67_LOGF("StreamManager: sink '%s' goes from PTP domain %d to %d",
                   sdp.sessionName.c_str(), domainBefore, sdp.ptpDomain);
    }

    // Also when it already listened there: whose stream it is may have changed,
    // and that is who it follows from here on.
    managed.sdp = sdp;
    managed.refusedOrigin.clear();
    managed.refusedMove.clear();
    describe(managed.info, sdp);
    recomputeActiveGrandmaster();
    return "";
}

std::optional<uint16_t> StreamManager::getSourcePort(const StreamID& id) const {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    const auto it = streams_.find(id);
    if (it == streams_.end() || !it->second.isTransmit) return std::nullopt;
    return it->second.sourcePort;
}

std::optional<StreamInfo> StreamManager::getStreamInfo(const StreamID& id) const {
    std::lock_guard<std::mutex> lock(streamsMutex_);

    auto it = streams_.find(id);
    if (it != streams_.end()) {
        return it->second.info;
    }

    return std::nullopt;
}

bool StreamManager::hasStream(const StreamID& id) const {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    return streams_.find(id) != streams_.end();
}

size_t StreamManager::getStreamCount() const {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    return streams_.size();
}

//
// Validation
//

void StreamManager::setCompatibilityProfile(CompatibilityProfileKind kind) {
    // Atomic rather than mutex-guarded: canAddStream() reads this, and it
    // is already called with streamsMutex_ held (from addStream) as well as
    // without it (when called directly) — so it can neither take the lock
    // itself nor rely on callers having taken it.
    profileKind_.store(kind, std::memory_order_relaxed);
    AES67_LOGF("StreamManager: compatibility profile set to '%s'",
               CompatibilityProfile::forKind(kind).displayName.c_str());
    // Deliberately does NOT re-validate streams already added: tightening
    // the profile shouldn't silently tear down running audio. It applies to
    // everything added from here on, and to the saved ones that were refused.
    retryUnloaded();
}

void StreamManager::adoptGrandmaster(const std::string& grandmaster) {
    if (grandmaster.empty()) return; // A stream that declares none says nothing
    std::lock_guard<std::mutex> lock(refClockMutex_);
    if (activeGrandmaster_.empty()) {
        activeGrandmaster_ = grandmaster;
    }
}

void StreamManager::recomputeActiveGrandmaster() {
    // Called with streamsMutex_ already held by the remove paths.
    //
    // Recompute from the streams that REMAIN rather than only clearing when
    // none are left: the grandmaster was adopted from the first stream that
    // declared one, so removing THAT stream while others (which may declare
    // none, or the same one) keep running has to re-derive it — otherwise a
    // stale grandmaster lingers and wrongly rejects the next stream that
    // names a different one. First remaining declarer wins, same rule as
    // adoption; empty if nothing left declares one.
    const std::string next = grandmasterOfStreams();
    std::lock_guard<std::mutex> lock(refClockMutex_);
    activeGrandmaster_ = next;
}

std::string StreamManager::grandmasterOfStreams(const StreamID* except) const {
    const auto declarer = std::find_if(streams_.begin(), streams_.end(), [&](const auto& entry) {
        return !entry.second.sdp.ptpMasterMAC.empty() &&
               (except == nullptr || entry.first != *except);
    });
    return declarer == streams_.end() ? std::string() : declarer->second.sdp.ptpMasterMAC;
}

std::string StreamManager::getActiveGrandmaster() const {
    std::lock_guard<std::mutex> lock(refClockMutex_);
    return activeGrandmaster_;
}

bool StreamManager::canAddStream(const SDPSession& sdp, bool isTransmit, std::string* errorOut) const {
    const StreamAdmission admission(admissionSettings());
    const uint32_t inUse =
        (isTransmit ? txChannelsInUse_ : rxChannelsInUse_).load(std::memory_order_relaxed);
    return admission.canCarry(sdp, isTransmit, errorOut) &&
           admission.hasRoomFor(sdp.numChannels, isTransmit, mapper_.getAvailableChannelCount(),
                                inUse, errorOut) &&
           admission.sharesClock(sdp, getActiveGrandmaster(), errorOut);
}

bool StreamManager::canTakePlaceOf(const StreamID& id, const SDPSession& sdp, bool isTransmit,
                                   std::string* errorOut) const {
    const StreamAdmission admission(admissionSettings());
    return admission.canCarry(sdp, isTransmit, errorOut) &&
           admission.sharesClock(sdp, grandmasterOfStreams(&id), errorOut);
}

AdmissionSettings StreamManager::admissionSettings() const {
    AdmissionSettings settings;
    settings.sampleRate = currentDeviceSampleRate_.load();
    settings.profile = profileKind_.load(std::memory_order_relaxed);
    settings.usableRxChannels = usableRxChannelCount_.load(std::memory_order_relaxed);
    settings.usableTxChannels = usableTxChannelCount_.load(std::memory_order_relaxed);
    settings.ignoreRefClockMismatch = ignoreRefClockMismatch_.load(std::memory_order_relaxed);
    return settings;
}

//
// Device State
//

void StreamManager::setIOActive(bool active) {
    std::vector<StreamInfo> changed;
    {
        std::lock_guard<std::mutex> lock(streamsMutex_);

        bool wasActive = ioActive_.exchange(active);
        if (wasActive == active) {
            return; // No state change
        }

        AES67_LOGF("StreamManager::setIOActive: %s %zu stream(s)",
                   active ? "Starting" : "Stopping", streams_.size());
        for (auto& [id, managed] : streams_) {
            const StreamState before = managed.info.state;
            if (active) {
                startIfDue(managed);
            } else {
                stop(managed);
            }
            if (managed.info.state != before) changed.push_back(managed.info);
        }
    }
    for (const StreamInfo& info : changed) notifyStreamStatusChanged(info);   // see announceAdded
}

bool StreamManager::setDeviceSampleRate(double sampleRate) {
    if (sampleRate < 44100 || sampleRate > 384000) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(streamsMutex_);

        // Check if any streams would be incompatible
        const bool allCompatible =
            std::all_of(streams_.begin(), streams_.end(), [&](const auto& pair) {
                return std::abs(pair.second.sdp.sampleRate - sampleRate) <= 0.1;
            });
        if (!allCompatible) return false;

        currentDeviceSampleRate_.store(sampleRate);
    }
    retryUnloaded();
    return true;
}

size_t StreamManager::getAvailableChannelCount() const {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    return mapper_.getAvailableChannelCount();
}

//
// Stream Creation Helpers
//

std::unique_ptr<RTPReceiver> StreamManager::createReceiver(
    const SDPSession& sdp,
    const ChannelMapping& mapping,
    size_t jitterBufferDepth,
    const std::string& networkInterface
) {
    // Receivers write decoded network audio to INPUT buffers (Network → Core Audio)
    return std::make_unique<RTPReceiver>(sdp, mapping, inputChannels_, jitterBufferDepth,
                                        networkInterface,
                                        playoutDelaySamples_.load(std::memory_order_relaxed));
}

std::unique_ptr<RTPTransmitter> StreamManager::createTransmitter(
    const SDPSession& sdp,
    const ChannelMapping& mapping,
    const std::string& networkInterface,
    uint16_t sourcePort
) {
    // Mark outgoing audio with whatever DSCP the active profile documents
    // for its gear (-1 = nothing documented, leave the socket unmarked).
    // This is the one place the profiles' recommendedDscp actually reaches
    // the wire — see CompatibilityProfile::recommendedDscp.
    const auto profile = CompatibilityProfile::forKind(profileKind_.load(std::memory_order_relaxed));
    const int effectiveDscp = resolveEffectiveDscp(sdp.dscp, profile.recommendedDscp);

    // Transmitters read audio from OUTPUT buffers (Core Audio → Network)
    //
    // The RTP timestamp follows the PTP clock of the stream's own domain, from
    // the moment there is one and it is locked.
    return std::make_unique<RTPTransmitter>(
        sdp, mapping, outputChannels_, networkInterface, sourcePort, effectiveDscp,
        clocks_.referenceFor(sdp.ptpDomain));
}

//
// Callback Invocation
//

void StreamManager::notify(const StreamCallback& which, const StreamInfo& info) {
    StreamCallback callback;
    {
        const std::lock_guard<std::mutex> lock(callbacksMutex_);
        callback = which;
    }
    if (callback) callback(info);
}

void StreamManager::notifyStreamAdded(const StreamInfo& info) { notify(streamAddedCallback_, info); }

void StreamManager::notifyStreamRemoved(const StreamInfo& info) {
    notify(streamRemovedCallback_, info);
}

void StreamManager::notifyStreamStatusChanged(const StreamInfo& info) {
    notify(streamStatusCallback_, info);
}

//
// Configuration Persistence
//

SavedStatus StreamManager::loadSavedStreams() {
    // Every stream restored here is announced after the lock goes, for the
    // reason addNew records: a callback is somebody else's code.
    std::vector<StreamInfo> restored;
    std::unique_lock<std::mutex> lock(streamsMutex_);

    unloaded_.clear();
    const SavedStreams saved = configManager_->load();
    for (const SavedStream& entry : saved.entries) {
        const std::string why = loadSavedStream(entry, restored);
        if (why.empty()) continue;
        // It stays in the file: the next save writes it back.
        unloaded_.keep(entry.text, why);
        AES67_LOGF("StreamManager: Saved stream '%s' not loaded, and kept in the file: %s",
                   unloaded_.all().back().name.c_str(), why.c_str());
    }
    AES67_LOGF("StreamManager: Loaded %zu streams, and %zu not",
              restored.size(), unloaded_.all().size());

    announceAdded(lock, restored);

    return saved.status;
}

std::string StreamManager::loadSavedStream(const SavedStream& entry,
                                           std::vector<StreamInfo>& loaded) {
    // Validated as it was read
    if (!entry.config) return "it cannot be read";
    const PersistedStreamConfig& config = *entry.config;
    if (!config.enabled) return "it is disabled";

    ManagedStream managed;
    managed.sdp = config.sdp;
    managed.mapping = config.mapping;
    // A file from before addStream() named these has the session's "-".
    if (!config.isTransmit && !config.sdp.isNamed()) {
        managed.sdp.sessionName = nameFor(config.sdp);
        managed.mapping.streamName = managed.sdp.sessionName;
    }
    // What the file says the stream is, not what its announcement says it
    // looks like from the outside: a sender announces a=recvonly, so the
    // direction read every transmit stream back as a receiver.
    managed.isTransmit = config.isTransmit;
    managed.jitterBufferDepth = config.jitterBufferDepth;
    managed.networkInterface = config.networkInterface;
    managed.networkInterfaceSetting = config.networkInterfaceSetting.value_or("");
    return admit(std::move(managed), loaded);
}

std::vector<UnloadedStream> StreamManager::getUnloadedStreams() const {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    return unloaded_.all();
}

bool StreamManager::saveAllStreams() {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    return saveAllStreamsInternal();
}

bool StreamManager::saveAllStreamsInternal() {
    // NOTE: Caller must hold streamsMutex_ lock

    std::vector<PersistedStreamConfig> configs;
    configs.reserve(streams_.size());

    // Convert all streams to persisted configs
    for (const auto& pair : streams_) {
        const auto& managed = pair.second;

        PersistedStreamConfig config = StreamConfigManager::createConfig(
            managed.sdp,
            managed.mapping,
            managed.info.description
        );
        // The role, written down rather than left to be guessed from the
        // announced direction on the way back in.
        config.isTransmit = managed.isTransmit;
        config.jitterBufferDepth = managed.jitterBufferDepth;
        config.networkInterfaceSetting = managed.networkInterfaceSetting;

        configs.push_back(config);
    }

    // What the file has besides them, as it has it.
    std::vector<std::string> kept;
    kept.reserve(unloaded_.all().size());
    for (const UnloadedStream& stream : unloaded_.all()) kept.push_back(stream.text);

    // Save to disk
    bool success = configManager_->saveConfig(configs, kept);

    if (success) {
        AES67_LOGF("StreamManager: Saved %zu stream configurations to disk", configs.size());
    } else {
        AES67_LOG("StreamManager: Failed to save stream configurations");
    }

    return success;
}

void StreamManager::autoSaveIfEnabled() {
    // Every real caller (addNew/removeStream/
    // updateMapping/repointReceiveStream/repointTransmitStream/
    // updateReceiveStreamsFromAnnouncement) lets streamsMutex_ go before
    // reaching this -- "see addNew" at each call site -- specifically so a callback and
    // the disk write happen outside the lock. This used to assume the
    // opposite ("we're already holding streamsMutex_") and called
    // saveAllStreamsInternal(), which iterates streams_ with no lock of its
    // own: a second thread (e.g. the SAP listener's
    // updateReceiveStreamsFromAnnouncement()) could be changing the same
    // std::map at the same time. Locking here, once, is what
    // saveAllStreams() already does for the same internal helper.
    if (autoSaveEnabled_) {
        std::lock_guard<std::mutex> lock(streamsMutex_);
        saveAllStreamsInternal();
    }
}

} // namespace AES67
