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
#include <fstream>
#include <sstream>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <set>

namespace AES67 {

namespace {

DomainClocks clocksOfThisHost() {
    // getClockForDomain() creates the clock and starts it.
    return {[](int domain) { PTPClockManager::getInstance().getClockForDomain(domain); },
            [](int domain) { PTPClockManager::getInstance().removeClock(domain); },
            [](int domain) {
                return PTPClockManager::getInstance().getDiagnostics(domain).isLocked;
            }};
}

/// How often the clocks that streams wait for are looked at.
constexpr std::chrono::milliseconds kLockCheckInterval{200};

} // namespace

StreamManager::StreamManager(DeviceChannelBuffers& inputChannels, DeviceChannelBuffers& outputChannels)
    : StreamManager(inputChannels, outputChannels, clocksOfThisHost())
{
}

StreamManager::StreamManager(DeviceChannelBuffers& inputChannels, DeviceChannelBuffers& outputChannels,
                             DomainClocks clocks)
    : inputChannels_(inputChannels)
    , outputChannels_(outputChannels)
    , clocks_(std::move(clocks))
    , configManager_(std::make_unique<StreamConfigManager>())
    , lockWatch_([this] { return startLockedStreams(); }, kLockCheckInterval)
{
}

PTPDiagnostics StreamManager::getPTPDiagnostics(int domain) {
    // Reports whatever is actually running — which, unless setPTPEnabled(true)
    // has been called, is nothing, and the disconnected defaults are the
    // honest answer. This manager holds no clock of its own: they are owned
    // by PTPClockManager's singleton, keyed by domain, because several
    // streams on the same domain must share one clock rather than each
    // starting its own.
    return PTPClockManager::getInstance().getDiagnostics(domain);
}

void StreamManager::setPTPEnabled(bool enabled) {
    clocks_.setEnabled(enabled);
    PTPClockManager::getInstance().setPTPEnabled(enabled);
    {
        // Clocks for the domains already in use, so enabling PTP after streams
        // exist behaves the same as enabling it before.
        std::lock_guard<std::mutex> lock(streamsMutex_);
        settleClocks();
    }
    AES67_LOGF("StreamManager: PTP %s", enabled ? "enabled" : "disabled");
}

void StreamManager::settleClocks() {
    std::set<int> domains;
    bool waiting = false;
    for (const auto& [id, managed] : streams_) {
        domains.insert(managed.sdp.ptpDomain);
        waiting = waiting || managed.info.waitingForLock;
    }
    clocks_.need(domains, /*keepOthers=*/clockHolds_ > 0);
    if (waiting) lockWatch_.wake();
}

std::shared_ptr<void> StreamManager::holdClocks() {
    {
        std::lock_guard<std::mutex> lock(streamsMutex_);
        ++clockHolds_;
    }
    return {this, [](StreamManager* manager) {
                std::lock_guard<std::mutex> lock(manager->streamsMutex_);
                --manager->clockHolds_;
                manager->settleClocks();
            }};
}

void StreamManager::waitForLockIfDue(ManagedStream& managed) {
    managed.info.waitingForLock = !clocks_.admits(managed.sdp.ptpDomain);
    if (managed.info.waitingForLock) {
        AES67_LOGF("StreamManager: '%s' waits for the PTP clock of domain %d to lock",
                   managed.sdp.sessionName.c_str(), managed.sdp.ptpDomain);
    }
}

bool StreamManager::startIfDue(ManagedStream& managed) {
    if (!ioActive_.load() || managed.info.waitingForLock) return true;
    return managed.isTransmit ? managed.transmitter->start() : managed.receiver->start();
}

bool StreamManager::startLockedStreams() {
    bool waiting = false;
    // Nobody above this catches: it is the body of a thread.
    try {
        std::vector<StreamInfo> started;
        {
            std::lock_guard<std::mutex> lock(streamsMutex_);
            for (auto& [id, managed] : streams_) {
                if (!managed.info.waitingForLock) continue;
                if (!clocks_.admits(managed.sdp.ptpDomain)) {
                    waiting = true;
                    continue;
                }
                managed.info.waitingForLock = false;
                const bool runs = startIfDue(managed);
                AES67_LOGF("StreamManager: the PTP clock of domain %d has locked; '%s' %s",
                           managed.sdp.ptpDomain, managed.sdp.sessionName.c_str(),
                           runs ? "starts" : "could not start, and is silent until audio restarts");
                started.push_back(managed.info);
            }
        }
        for (const StreamInfo& info : started) notifyStreamStatusChanged(info);   // see addStream
    } catch (const std::exception& e) {
        AES67_LOGF("StreamManager: starting the streams that waited threw: %s", e.what());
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
    streamAddedCallback_ = nullptr;
    streamRemovedCallback_ = nullptr;
    streamStatusCallback_ = nullptr;

    // removeAllStreams() joins threads, closes sockets and touches containers,
    // any of which can throw. Letting that out of a destructor during unwinding
    // is std::terminate, and this one runs at driver teardown, where an
    // exception is already plausible.
    try {
        removeAllStreams();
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

} // namespace

StreamID StreamManager::addStream(const SDPSession& sdp) {
    // Auto-create channel mapping
    auto optMapping = mapper_.createDefaultMapping(sdp);
    if (!optMapping) {
        AES67_LOGF("StreamManager::addStream: failed to create default mapping for '%s' (%u channels)",
                   sdp.sessionName.c_str(), sdp.numChannels);
        return StreamID::null();
    }

    return addStream(sdp, *optMapping);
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

StreamID StreamManager::addStream(const SDPSession& session, const ChannelMapping& mapping) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    SDPSession sdp = session;
    sdp.sessionName = nameFor(session);

    // Validate stream can be added
    std::string error;
    if (!canAddStream(sdp, /*isTransmit=*/false, &error)) {
        AES67_LOGF("StreamManager::addStream: validation failed for '%s': %s",
                   sdp.sessionName.c_str(), error.c_str());
        return StreamID::null();
    }

    // Generate unique stream ID
    StreamID id = StreamID::generate();

    // Check if stream already exists (shouldn't happen with UUIDs but be safe)
    if (streams_.find(id) != streams_.end()) {
        AES67_LOGF("StreamManager::addStream: duplicate stream ID for '%s'",
                   sdp.sessionName.c_str());
        return StreamID::null();
    }

    // Create complete mapping with stream ID
    ChannelMapping completeMapping = mapping;
    completeMapping.streamID = id;
    completeMapping.streamName = sdp.sessionName;
    completeMapping.streamChannelCount = sdp.numChannels;
    completeMapping.deviceChannelCount = sdp.numChannels;

    // Add mapping to mapper
    if (!mapper_.addMapping(completeMapping)) {
        AES67_LOGF("StreamManager::addStream: mapper rejected mapping for '%s' (devCh=%zu, count=%u)",
                   sdp.sessionName.c_str(), mapping.deviceChannelStart, sdp.numChannels);
        return StreamID::null();
    }

    // Create managed stream
    ManagedStream managed;
    managed.sdp = sdp;
    managed.mapping = completeMapping;
    managed.isTransmit = false;

    // Create RTP receiver. createReceiver ends in make_unique and either
    // returns an object or throws, so there is no null to test for.
    managed.receiver = createReceiver(sdp, completeMapping);

    // Only start receiver if IO is active (a Core Audio client has called StartIO)
    // and no lock is waited for. Otherwise the stream is created dormant and will
    // be started by setIOActive(true) or by startLockedStreams().
    waitForLockIfDue(managed);
    if (!startIfDue(managed)) {
        AES67_LOGF("StreamManager::addStream: failed to start RTP receiver for '%s' (%s:%u)",
                   sdp.sessionName.c_str(), sdp.connectionAddress.c_str(), sdp.port);
        mapper_.removeMapping(id);
        return StreamID::null();
    }

    // Build stream info
    managed.info.id = id;
    describe(managed.info, sdp);

    // State
    managed.info.isActive = true;
    managed.info.isConnected = false;
    managed.info.startTime = std::chrono::steady_clock::now();

    // Store stream
    streams_[id] = std::move(managed);
    rxChannelsInUse_.fetch_add(sdp.numChannels, std::memory_order_relaxed);
    adoptGrandmaster(sdp.ptpMasterMAC);
    settleClocks();

    // Copy what the notification needs, then let the lock go BEFORE calling
    // out or touching the disk. A callback runs somebody else's code — the
    // Manager app's, the IS-05 patcher's — and any of it that asks this
    // object a question deadlocks on a mutex that is not recursive
    // (2026-09-04 audit). Writing the config file under the lock only added
    // disk latency to every caller.
    const StreamInfo added = streams_[id].info;
    lock.unlock();

    notifyStreamAdded(added);
    autoSaveIfEnabled();

    return id;
}

StreamID StreamManager::importSDPFile(const std::string& filepath) {
    // Read SDP file
    std::ifstream file(filepath);
    if (!file.is_open()) {
        return StreamID::null();
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    std::string sdpContent = buffer.str();

    // Parse SDP
    auto sdpSession = SDPParser::parseString(sdpContent);
    if (!sdpSession) {
        return StreamID::null();
    }

    // Add stream with auto-mapping
    return addStream(*sdpSession);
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

    return addStream(*sdpSession);
}

bool StreamManager::removeStream(const StreamID& id) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    auto it = streams_.find(id);
    if (it == streams_.end()) {
        // One that is only in the settings file is removed from there.
        if (!unloaded_.forget(id)) return false;
        lock.unlock();
        autoSaveIfEnabled();
        return true;
    }

    // Save info for callback before deletion
    StreamInfo info = it->second.info;

    // Stop receiver/transmitter
    if (it->second.receiver) {
        it->second.receiver->stop();
    }
    if (it->second.transmitter) {
        it->second.transmitter->stop();
    }

    // Remove from mapper
    mapper_.removeMapping(id);

    // Keep the running totals in step with what's actually still open.
    (it->second.isTransmit ? txChannelsInUse_ : rxChannelsInUse_)
        .fetch_sub(it->second.sdp.numChannels, std::memory_order_relaxed);

    // Remove from map
    streams_.erase(it);

    // With nothing running there's no clock to agree with any more, so the
    // next stream — whatever grandmaster it names — sets the new one.
    recomputeActiveGrandmaster();
    settleClocks();

    lock.unlock();   // see addStream: callbacks and disk go outside the lock

    notifyStreamRemoved(info);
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
            if (pair.second.receiver) {
                pair.second.receiver->stop();
            }
            if (pair.second.transmitter) {
                pair.second.transmitter->stop();
            }
            removed.push_back(pair.second.info);
        }

        streams_.clear();
        mapper_.clearAll();
        rxChannelsInUse_.store(0, std::memory_order_relaxed);
        txChannelsInUse_.store(0, std::memory_order_relaxed);
        recomputeActiveGrandmaster();
        settleClocks();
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
    int dscp
) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    // Build SDP session for transmit stream
    SDPSession sdp = announcedTxSession(name, multicastIP, port, numChannels,
                                        currentDeviceSampleRate_.load(), dscp);

    // Validate
    std::string error;
    if (!canAddStream(sdp, /*isTransmit=*/true, &error)) {
        AES67_LOGF("StreamManager::createTxStream: validation failed for '%s': %s",
                   name.c_str(), error.c_str());
        return StreamID::null();
    }

    // Generate stream ID
    StreamID id = StreamID::generate();

    // Create complete mapping with stream ID
    ChannelMapping completeMapping = mapping;
    completeMapping.streamID = id;
    completeMapping.streamName = name;
    completeMapping.streamChannelCount = numChannels;
    completeMapping.deviceChannelCount = numChannels;

    // Add mapping
    if (!mapper_.addMapping(completeMapping)) {
        AES67_LOGF("StreamManager::createTxStream: mapper rejected mapping for '%s' (devCh=%zu, count=%u)",
                   name.c_str(), mapping.deviceChannelStart, numChannels);
        return StreamID::null();
    }

    // Create managed stream
    ManagedStream managed;
    managed.sdp = sdp;
    managed.mapping = completeMapping;
    managed.isTransmit = true;

    // Create RTP transmitter. Same as the receiver above: make_unique either
    // returns an object or throws.
    managed.transmitter = createTransmitter(sdp, completeMapping, /*networkInterface=*/"", sourcePort);
    managed.sourcePort = sourcePort;

    // When it starts: see addStream.
    waitForLockIfDue(managed);
    if (!startIfDue(managed)) {
        AES67_LOGF("StreamManager::createTxStream: failed to start RTP transmitter for '%s' (%s:%u)",
                   name.c_str(), multicastIP.c_str(), port);
        mapper_.removeMapping(id);
        return StreamID::null();
    }

    // Build stream info
    managed.info.id = id;
    describe(managed.info, sdp);
    managed.info.isActive = true;
    managed.info.startTime = std::chrono::steady_clock::now();

    // Store stream
    streams_[id] = std::move(managed);
    txChannelsInUse_.fetch_add(numChannels, std::memory_order_relaxed);
    adoptGrandmaster(sdp.ptpMasterMAC);
    settleClocks();

    const StreamInfo added = streams_[id].info;
    lock.unlock();   // see addStream

    notifyStreamAdded(added);
    autoSaveIfEnabled();

    return id;
}

namespace {

/// PTP grandmaster identifiers arrive written every which way —
/// "00-1B-21-AC-B5-4F", "00:1b:21:ac:b5:4f" — so compare them stripped of
/// separators and case. Two spellings of the same clock are the same
/// clock, and refusing a stream over punctuation would be worse than not
/// checking at all.
std::string normalizeGrandmaster(const std::string& id) {
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        if (c == '-' || c == ':' || c == '.') continue;
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
    return out;
}

} // namespace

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

bool StreamManager::exportSDPFile(const StreamID& id, const std::string& filepath) {
    std::lock_guard<std::mutex> lock(streamsMutex_);

    auto it = streams_.find(id);
    if (it == streams_.end()) {
        return false;
    }

    // Generate SDP content
    const std::string sdpContent = it->second.isTransmit
        ? SDPParser::generate(it->second.sdp)
        : SDPParser::generateReceived(it->second.sdp);
    if (sdpContent.empty()) {
        return false;
    }

    // Write to file
    std::ofstream file(filepath);
    if (!file.is_open()) {
        return false;
    }

    file << sdpContent;
    return true;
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

    // Update mapper
    const ChannelMapping oldMapping = it->second.mapping;
    ChannelMapping completeMapping = newMapping;
    completeMapping.streamID = id;
    completeMapping.streamName = it->second.mapping.streamName;
    completeMapping.streamChannelCount = it->second.sdp.numChannels;

    if (!mapper_.updateMapping(completeMapping)) {
        return false;
    }

    // Update receiver/transmitter before committing anything the caller can
    // read back: mapper_.updateMapping() above already replaced this
    // stream's entry in the mapper's own bookkeeping, and if the RTP
    // object's own updateMapping refuses the same mapping, that commit has
    // to be undone rather than left standing while it->second.mapping still
    // names the mapping the live receiver or transmitter is actually
    // running under -- StreamManager's records and the RTP object's own
    // state disagreeing, with the false return the only sign anything went
    // wrong.
    bool updated = false;
    if (it->second.receiver) {
        updated = it->second.receiver->updateMapping(completeMapping);
    } else if (it->second.transmitter) {
        updated = it->second.transmitter->updateMapping(completeMapping);
    }

    if (!updated) {
        // oldMapping was accepted once already, so this call is expected to
        // succeed; if it somehow does not, the mapper's bookkeeping is left
        // pointing at a mapping neither RTP object is running, which is the
        // pre-existing failure mode this restores rather than worsens.
        mapper_.updateMapping(oldMapping);
        return false;
    }

    // Only now: the mapper and the RTP object agree, so this is safe to hand
    // back to whoever reads it->second.mapping next.
    it->second.mapping = completeMapping;

    const StreamInfo changed = it->second.info;
    lock.unlock();   // see addStream

    notifyStreamStatusChanged(changed);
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

    std::vector<StreamInfo> activeStreams;
    for (const auto& pair : streams_) {
        if (pair.second.info.isActive) {
            activeStreams.push_back(pair.second.info);
        }
    }

    return activeStreams;
}

std::vector<SDPSession> StreamManager::getTransmitSessions() const {
    // The full SDP of every TX stream — what SAP announcement broadcasts so
    // other AES67 gear can discover and subscribe to what this driver
    // sends. RX streams are not announced: they are things this driver
    // receives, not sources it offers.
    std::lock_guard<std::mutex> lock(streamsMutex_);

    std::vector<SDPSession> sessions;
    for (const auto& pair : streams_) {
        if (pair.second.isTransmit) {
            sessions.push_back(pair.second.sdp);
        }
    }
    return sessions;
}

std::vector<SDPSession> StreamManager::getReceiveSessions() const {
    std::vector<SDPSession> sessions;
    for (auto& stream : getReceiveStreams()) sessions.push_back(std::move(stream.second));
    return sessions;
}

std::vector<std::pair<StreamID, SDPSession>> StreamManager::getReceiveStreams() const {
    std::lock_guard<std::mutex> lock(streamsMutex_);

    std::vector<std::pair<StreamID, SDPSession>> receiving;
    for (const auto& pair : streams_) {
        if (!pair.second.isTransmit) receiving.emplace_back(pair.first, pair.second.sdp);
    }
    return receiving;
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
            if (d == SinkFollowDecision::Follow &&
                moveReceiver(pair.first, s, asFollowedBy(s.sdp, announced))) {
                moved.push_back(s.info);
            }
        }
    }

    for (const StreamInfo& info : moved) notifyStreamStatusChanged(info);   // see addStream
    if (!moved.empty()) autoSaveIfEnabled();
    return moved.size();
}

bool StreamManager::repointReceiveStream(const StreamID& id, const SDPSession& wanted) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    const auto it = streams_.find(id);
    if (it == streams_.end() || it->second.isTransmit) return false;
    if (!moveReceiver(id, it->second, wanted)) return false;

    const StreamInfo changed = it->second.info;
    lock.unlock();   // see addStream

    notifyStreamStatusChanged(changed);
    autoSaveIfEnabled();
    return true;
}

bool StreamManager::moveReceiver(const StreamID& id, ManagedStream& managed, SDPSession sdp) {
    const auto refuse = [&managed](const std::string& why) {
        if (managed.refusedMove != why) {
            AES67_LOGF("StreamManager: '%s' not re-pointed: %s",
                       managed.sdp.sessionName.c_str(), why.c_str());
        }
        managed.refusedMove = why;
        return false;
    };

    // The sink keeps its name, whoever sends, and remembers the sender's to
    // follow it by.
    if (!sdp.senderName && sdp.sessionName != managed.sdp.sessionName) {
        sdp.senderName = sdp.sessionName;
    }
    sdp.sessionName = managed.sdp.sessionName;

    if (sdp.numChannels != managed.sdp.numChannels) {
        return refuse("it has " + std::to_string(managed.sdp.numChannels) +
                      " channels and what it was pointed at has " +
                      std::to_string(sdp.numChannels) + " (needs manual re-map)");
    }

    if (!sameTransport(managed.sdp, sdp)) {
        std::string error;
        if (!canCarry(sdp, /*isTransmit=*/false, &error, &id)) return refuse(error);

        // The address of the interface, again: it may have another one by now.
        // Only what a file asked for; a stream added here listens on them all.
        std::string interfaceIP = managed.networkInterface;
        if (!interfaceIP.empty()) {
            const std::string& setting = managed.networkInterfaceSetting;
            const std::string now = resolveInterface_(setting == "auto" ? "" : setting);
            if (!now.empty()) interfaceIP = now;
        }

        // One that has its audio keeps it while it stays on its clock, locked or
        // not; on another it waits, as a new stream does.
        const bool waited = managed.info.waitingForLock;
        const bool waits = (waited || sdp.ptpDomain != managed.sdp.ptpDomain) &&
                           !clocks_.admits(sdp.ptpDomain);

        auto receiver = createReceiver(sdp, managed.mapping, managed.jitterBufferDepth, interfaceIP);
        if (ioActive_.load()) {
            // The old one first: both write to the same rings, and a ring has
            // one writer.
            managed.receiver->stop();
            if (!waits && !receiver->start()) {
                const bool back = waited || managed.receiver->start();
                return refuse("could not listen at " + sdp.connectionAddress + ":" +
                              std::to_string(sdp.port) +
                              (back ? "; it stays where it was"
                                    : ", nor again where it was, so it is silent until "
                                      "audio restarts"));
            }
        }
        managed.receiver = std::move(receiver);
        managed.networkInterface = interfaceIP;
        managed.info.waitingForLock = waits;
        AES67_LOGF("StreamManager: sink '%s' re-pointed to %s:%u (%s %u ch @ %u Hz)%s",
                   sdp.sessionName.c_str(), sdp.connectionAddress.c_str(), sdp.port,
                   sdp.encoding.c_str(), sdp.numChannels, sdp.sampleRate,
                   waits ? ", where it waits for the PTP lock" : "");
    }

    // Also when it already listened there: whose stream it is may have changed,
    // and that is who it follows from here on.
    managed.sdp = sdp;
    managed.refusedOrigin.clear();
    managed.refusedMove.clear();
    describe(managed.info, sdp);
    recomputeActiveGrandmaster();
    settleClocks();
    return true;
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
    // without it (from getAddStreamError) — so it can neither take the lock
    // itself nor rely on callers having taken it.
    profileKind_.store(kind, std::memory_order_relaxed);
    AES67_LOGF("StreamManager: compatibility profile set to '%s'",
               CompatibilityProfile::forKind(kind).displayName.c_str());
    // Deliberately does NOT re-validate streams already added: tightening
    // the profile shouldn't silently tear down running audio. It applies to
    // everything added from here on.
}

CompatibilityProfileKind StreamManager::getCompatibilityProfileKind() const {
    return profileKind_.load(std::memory_order_relaxed);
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
    return canCarry(sdp, isTransmit, errorOut, /*inPlaceOf=*/nullptr);
}

bool StreamManager::canCarry(const SDPSession& sdp, bool isTransmit, std::string* errorOut,
                             const StreamID* inPlaceOf) const {
    if (!validateSampleRate(sdp, errorOut)) {
        return false;
    }

    if (inPlaceOf == nullptr && !validateChannelAvailability(sdp.numChannels, errorOut)) {
        return false;
    }

    if (!validatePacketBudget(sdp, errorOut)) {
        return false;
    }

    if (!validateNetworkConfig(sdp, errorOut)) {
        return false;
    }

    // Profile limits last: the checks above are about whether this driver
    // can carry the stream at all, this one is about whether the gear we're
    // pointed at would accept it.
    const auto profile = CompatibilityProfile::forKind(
        profileKind_.load(std::memory_order_relaxed));
    if (!profile.validate(describeStream(sdp), isTransmit, errorOut)) {
        return false;
    }

    // maxTotalChannels is cumulative across every stream in this direction
    // while the profile is active — CompatibilityProfile::validate() can't
    // check it, it only ever sees one SDPSession at a time.
    if (inPlaceOf == nullptr && profile.maxTotalChannels > 0) {
        const uint32_t inUse = (isTransmit ? txChannelsInUse_ : rxChannelsInUse_)
                                    .load(std::memory_order_relaxed);
        if (inUse + sdp.numChannels > profile.maxTotalChannels) {
            if (errorOut) {
                *errorOut = profile.displayName + ": " + std::to_string(sdp.numChannels) +
                           " more channels would bring total " + (isTransmit ? "TX" : "RX") +
                           " usage to " + std::to_string(inUse + sdp.numChannels) +
                           ", over its " + std::to_string(profile.maxTotalChannels) + "-channel limit";
            }
            return false;
        }
    }

    // User-configured per-direction cap (DeviceChannelSettings.rx/tx via
    // setUsableChannelCount/setUsableTxChannelCount) — same cumulative check
    // as maxTotalChannels above, just driven by the user's own selector
    // instead of the active profile. Checked in addition to, not instead of,
    // the profile limit: whichever is stricter wins.
    const uint32_t usableCount = (isTransmit ? usableTxChannelCount_ : usableRxChannelCount_)
                                      .load(std::memory_order_relaxed);
    if (inPlaceOf == nullptr && usableCount > 0) {
        const uint32_t inUse = (isTransmit ? txChannelsInUse_ : rxChannelsInUse_)
                                    .load(std::memory_order_relaxed);
        if (inUse + sdp.numChannels > usableCount) {
            if (errorOut) {
                *errorOut = std::to_string(sdp.numChannels) +
                           " more channels would bring total " + (isTransmit ? "TX" : "RX") +
                           " usage to " + std::to_string(inUse + sdp.numChannels) +
                           ", over the " + std::to_string(usableCount) +
                           " channels selected for " + (isTransmit ? "output" : "input") +
                           " in ManagerApp";
            }
            return false;
        }
    }

    // The PTP lock is not asked here. The clock of a domain runs because a
    // stream needs it, so a stream refused for want of the lock would never
    // see it come: it is taken, and waits (waitForLockIfDue).

    // Reference clock last: everything above is about whether the stream
    // is well-formed for this profile; this is about whether it can share
    // a clock with what's already running. Two streams on different
    // grandmasters drift, and drift is the kind of fault that sounds like
    // "something is subtly wrong" for hours before anyone finds it.
    if (!ignoreRefClockMismatch_.load(std::memory_order_relaxed) && !sdp.ptpMasterMAC.empty()) {
        std::string active;
        if (inPlaceOf != nullptr) {
            active = grandmasterOfStreams(inPlaceOf);
        } else {
            std::lock_guard<std::mutex> lock(refClockMutex_);
            active = activeGrandmaster_;
        }
        if (!active.empty() &&
            normalizeGrandmaster(active) != normalizeGrandmaster(sdp.ptpMasterMAC)) {
            if (errorOut) {
                *errorOut = "PTP grandmaster " + sdp.ptpMasterMAC +
                            " differs from the one every current stream uses (" + active +
                            ") — streams on different grandmasters drift against each other";
            }
            return false;
        }
    }

    return true;
}

std::string StreamManager::getAddStreamError(const SDPSession& sdp, bool isTransmit) const {
    std::string error;
    canAddStream(sdp, isTransmit, &error);
    return error;
}

//
// Device State
//

void StreamManager::setIOActive(bool active) {
    std::lock_guard<std::mutex> lock(streamsMutex_);

    bool wasActive = ioActive_.exchange(active);
    if (wasActive == active) {
        return; // No state change
    }

    if (active) {
        AES67_LOGF("StreamManager::setIOActive: Starting %zu stream(s)", streams_.size());
        for (auto& [id, managed] : streams_) startIfDue(managed);
    } else {
        AES67_LOGF("StreamManager::setIOActive: Stopping %zu stream(s)", streams_.size());
        for (auto& [id, managed] : streams_) {
            if (managed.receiver) {
                managed.receiver->stop();
            }
            if (managed.transmitter) {
                managed.transmitter->stop();
            }
        }
    }
}

bool StreamManager::setDeviceSampleRate(double sampleRate) {
    if (sampleRate < 44100 || sampleRate > 384000) {
        return false;
    }

    std::lock_guard<std::mutex> lock(streamsMutex_);

    // Check if any streams would be incompatible
    const bool allCompatible = std::all_of(streams_.begin(), streams_.end(), [&](const auto& pair) {
        return std::abs(pair.second.sdp.sampleRate - sampleRate) <= 0.1;
    });
    if (!allCompatible) return false;

    currentDeviceSampleRate_.store(sampleRate);
    return true;
}

size_t StreamManager::getAvailableChannelCount() const {
    std::lock_guard<std::mutex> lock(streamsMutex_);
    return mapper_.getAvailableChannelCount();
}

//
// Validation Helpers
//

bool StreamManager::validateSampleRate(const SDPSession& sdp, std::string* errorOut) const {
    const double deviceRate = currentDeviceSampleRate_.load();

    if (std::abs(sdp.sampleRate - deviceRate) > 0.1) {
        if (errorOut) {
            *errorOut = "Sample rate mismatch: stream=" + std::to_string(static_cast<int>(sdp.sampleRate)) +
                       " Hz, device=" + std::to_string(static_cast<int>(deviceRate)) + " Hz";
        }
        return false;
    }

    return true;
}

bool StreamManager::validateChannelAvailability(uint16_t numChannels, std::string* errorOut) const {
    if (numChannels == 0 || numChannels > 128) {
        if (errorOut) {
            *errorOut = "Invalid channel count: " + std::to_string(numChannels) + " (must be 1-128)";
        }
        return false;
    }

    size_t available = mapper_.getAvailableChannelCount();
    if (numChannels > available) {
        if (errorOut) {
            *errorOut = "Insufficient channels: need " + std::to_string(numChannels) +
                       ", have " + std::to_string(available);
        }
        return false;
    }

    return true;
}

bool StreamManager::validatePacketBudget(const SDPSession& sdp, std::string* errorOut) const {
    // An encoding the codec does not carry is rejected by the profile check
    // with a better message than this one could give; a zero-length packet
    // is clamped to one frame by the transmitter and receiver alike. Neither
    // is a budget question.
    const size_t bytesPerSample = PacketBudget::bytesPerSample(sdp.encoding);
    const uint32_t frames = PacketBudget::framesPerPacket(sdp.sampleRate, sdp.ptimeUs, sdp.framecount);
    if (bytesPerSample == 0 || frames == 0) return true;

    if (PacketBudget::fits(sdp.numChannels, bytesPerSample, frames)) return true;

    if (errorOut) {
        // Say what would fit, in the terms the stream was described in: the
        // channel count at this packet time, and the packet time at this
        // channel count. A RAVENNA stream is usually fixed in channels and
        // free in packet time, an AES67 one the other way round.
        const uint16_t maxChannels = PacketBudget::maxChannelsPerPacket(bytesPerSample, frames);
        const uint32_t maxFrames = PacketBudget::maxFramesPerPacket(sdp.numChannels, bytesPerSample);
        const uint32_t maxPtimeUs = sdp.sampleRate > 0
            ? static_cast<uint32_t>((static_cast<uint64_t>(maxFrames) * 1000000ULL) / sdp.sampleRate)
            : 0;
        *errorOut = std::to_string(sdp.numChannels) + " channels of " + sdp.encoding + " at " +
                    std::to_string(frames) + " samples per packet is a " +
                    std::to_string(PacketBudget::rtpPacketBytes(sdp.numChannels, bytesPerSample, frames)) +
                    "-byte packet, over the " + std::to_string(PacketBudget::kMaxRtpPacketBytes) +
                    " an Ethernet frame carries: at this packet time up to " +
                    std::to_string(maxChannels) + " channels fit, and for " +
                    std::to_string(sdp.numChannels) + " channels a packet time of at most " +
                    std::to_string(maxPtimeUs) + " us (" + std::to_string(maxFrames) + " samples) does";
    }
    return false;
}

bool StreamManager::validateNetworkConfig(const SDPSession& sdp, std::string* errorOut) const {
    if (sdp.connectionAddress.empty()) {
        if (errorOut) {
            *errorOut = "Missing multicast IP address";
        }
        return false;
    }

    // Check for valid multicast range (239.x.x.x for AES67)
    if (sdp.connectionAddress.substr(0, 4) != "239.") {
        if (errorOut) {
            *errorOut = "Invalid multicast IP: " + sdp.connectionAddress +
                       " (AES67 requires 239.x.x.x)";
        }
        return false;
    }

    if (sdp.port == 0) {
        if (errorOut) {
            *errorOut = "Invalid port: 0";
        }
        return false;
    }

    // Check multicast routing configuration
    // Get primary ethernet interface for the check
    std::string primaryIface = NetworkUtils::getPrimaryEthernetInterface();

    if (!NetworkUtils::hasMulticastRoute(primaryIface)) {
        if (errorOut) {
            std::string iface = primaryIface.empty() ? "en0" : primaryIface;
            *errorOut = "WARNING: Multicast routing not configured. Audio may not flow.\n"
                       "To fix, run: " + NetworkUtils::getMulticastRouteCommand(iface) + "\n"
                       "Stream will be added but may not receive traffic.";
        }
        // Log warning but don't block stream addition
        AES67_LOG("WARNING: Multicast routing not configured - audio may not flow");
        if (!primaryIface.empty()) {
            AES67_LOGF("Run: %s", NetworkUtils::getMulticastRouteCommand(primaryIface).c_str());
        }
        // Return true to allow stream addition with warning
    }

    return true;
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
        [domain = sdp.ptpDomain, &clocks = PTPClockManager::getInstance()] {
            return clocks.getLockedTimeForDomain(domain);
        });
}

//
// Callback Invocation
//

void StreamManager::notifyStreamAdded(const StreamInfo& info) {
    if (streamAddedCallback_) {
        streamAddedCallback_(info);
    }
}

void StreamManager::notifyStreamRemoved(const StreamInfo& info) {
    if (streamRemovedCallback_) {
        streamRemovedCallback_(info);
    }
}

void StreamManager::notifyStreamStatusChanged(const StreamInfo& info) {
    if (streamStatusCallback_) {
        streamStatusCallback_(info);
    }
}

//
// Configuration Persistence
//

bool StreamManager::loadSavedStreams() {
    // Every stream restored here is announced after the lock goes, for the
    // reason addStream records: a callback is somebody else's code.
    std::vector<StreamInfo> restored;
    std::unique_lock<std::mutex> lock(streamsMutex_);

    // Load configurations from disk
    unloaded_.clear();
    auto saved = configManager_->loadEntries();
    if (!saved) {
        AES67_LOG("StreamManager: No saved stream configurations found");
        return false;
    }

    AES67_LOGF("StreamManager: Loading %zu saved stream configurations", saved->size());

    for (auto& entry : *saved) {
        // Whatever is not loaded stays in the file: the next save writes it back.
        const auto passOver = [this, &entry](const std::string& why) {
            unloaded_.keep(entry.text, why);
            AES67_LOGF("StreamManager: Saved stream '%s' not loaded, and kept in the file: %s",
                       unloaded_.all().back().name.c_str(), why.c_str());
        };

        // Validated as it was read
        if (!entry.config) {
            passOver("it cannot be read");
            continue;
        }
        PersistedStreamConfig& config = *entry.config;

        if (!config.enabled) {
            passOver("it is disabled");
            continue;
        }

        // Check if stream can be added (validate sample rate, channels, etc.)
        std::string error;
        if (!canAddStream(config.sdp, /*isTransmit=*/false, &error)) {
            passOver(error);
            continue;
        }

        // A file from before addStream() named these has the session's "-".
        if (!config.isTransmit && !config.sdp.isNamed()) {
            config.sdp.sessionName = nameFor(config.sdp);
            config.mapping.streamName = config.sdp.sessionName;
        }

        // Generate new StreamID (use the one from saved mapping)
        const StreamID id = config.mapping.streamID;

        // Check if stream already exists
        if (streams_.find(id) != streams_.end()) {
            passOver("another stream has its id");
            continue;
        }

        // Add mapping to mapper
        if (!mapper_.addMapping(config.mapping)) {
            passOver("another stream has its channels");
            continue;
        }

        // Create managed stream
        ManagedStream managed;
        managed.sdp = config.sdp;
        managed.mapping = config.mapping;
        // What the file says the stream is, not what its announcement says it
        // looks like from the outside: a sender announces a=recvonly, so the
        // direction read every transmit stream back as a receiver.
        managed.isTransmit = config.isTransmit;
        managed.jitterBufferDepth = config.jitterBufferDepth;
        managed.networkInterface = config.networkInterface;
        managed.networkInterfaceSetting = config.networkInterfaceSetting.value_or("");

        // Create RTP receiver or transmitter. When it starts: see addStream.
        if (managed.isTransmit) {
            managed.transmitter = createTransmitter(config.sdp, config.mapping, config.networkInterface);
        } else {
            managed.receiver = createReceiver(config.sdp, config.mapping, config.jitterBufferDepth, config.networkInterface);
        }
        waitForLockIfDue(managed);
        if (!startIfDue(managed)) {
            mapper_.removeMapping(id);
            passOver("it could not be started");
            continue;
        }

        // Build stream info (same as in addStream)
        managed.info.id = id;
        describe(managed.info, config.sdp);
        managed.info.isActive = true;
        managed.info.isConnected = false;
        managed.info.startTime = std::chrono::steady_clock::now();

        // Count it toward the direction it actually is. A persisted
        // sendonly/sendrecv stream is restored as a TX transmitter above,
        // so it belongs in the TX total; counting every restored stream as
        // RX (as this once did) meant removeStream() later decremented
        // txChannelsInUse_ for a stream that was never added to it, wrapping
        // the unsigned counter and jamming the TX cap.
        const bool restoredIsTransmit = managed.isTransmit;

        // Store stream
        streams_[id] = std::move(managed);
        (restoredIsTransmit ? txChannelsInUse_ : rxChannelsInUse_)
            .fetch_add(config.sdp.numChannels, std::memory_order_relaxed);
        adoptGrandmaster(config.sdp.ptpMasterMAC);

        restored.push_back(streams_[id].info);

        AES67_LOGF("StreamManager: Loaded stream: %s (%s)",
                  config.sdp.sessionName.c_str(),
                  id.toString().c_str());
    }
    settleClocks();

    AES67_LOGF("StreamManager: Loaded %zu streams, and %zu not",
              restored.size(), unloaded_.all().size());

    lock.unlock();
    for (const StreamInfo& info : restored) {
        notifyStreamAdded(info);
    }

    return !restored.empty();
}

bool StreamManager::hasSavedFile() const {
    return configManager_->fileExists();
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
    // Every real caller (addStream/removeStream/createTxStream/
    // updateMapping/repointReceiveStream/
    // updateReceiveStreamsFromAnnouncement) lets streamsMutex_ go before
    // reaching this -- "see addStream" at each call site -- specifically so a callback and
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
