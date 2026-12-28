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
#include "NetworkEngine/Discovery/SessionDirectory.h"
#include "Driver/DebugLog.h"
#include <algorithm>
#include <fstream>
#include <sstream>
#include <cctype>
#include <cstdlib>
#include <ctime>

namespace AES67 {

StreamManager::StreamManager(DeviceChannelBuffers& inputChannels, DeviceChannelBuffers& outputChannels)
    : inputChannels_(inputChannels)
    , outputChannels_(outputChannels)
    , configManager_(std::make_unique<StreamConfigManager>())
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
    ptpEnabled_.store(enabled, std::memory_order_relaxed);
    PTPClockManager::getInstance().setPTPEnabled(enabled);

    if (enabled) {
        // Start clocks for the domains already in use, so enabling PTP
        // after streams exist behaves the same as enabling it before.
        std::vector<int> domains;
        {
            std::lock_guard<std::mutex> lock(streamsMutex_);
            for (const auto& [id, managed] : streams_) {
                domains.push_back(managed.sdp.ptpDomain);
            }
        }
        for (int domain : domains) {
            ensurePTPClockForDomain(domain);
        }
    }
    AES67_LOGF("StreamManager: PTP %s", enabled ? "enabled" : "disabled");
}

void StreamManager::ensurePTPClockForDomain(int domain) {
    if (!ptpEnabled_.load(std::memory_order_relaxed)) return;
    if (domain < 0) return; // -1 is SDP's "no PTP on this stream"

    // getClockForDomain() creates and starts the clock if this domain
    // doesn't have one yet, and returns the existing one otherwise — so
    // calling it per stream is safe and is what makes streams on the same
    // domain share a single clock.
    PTPClockManager::getInstance().getClockForDomain(domain);
    AES67_LOGF("StreamManager: PTP clock active for domain %d", domain);
}

StreamManager::~StreamManager() {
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

    // Only start receiver if IO is active (a Core Audio client has called StartIO).
    // Otherwise the stream is created dormant and will be started by setIOActive(true).
    if (ioActive_.load()) {
        if (!managed.receiver->start()) {
            AES67_LOGF("StreamManager::addStream: failed to start RTP receiver for '%s' (%s:%u)",
                       sdp.sessionName.c_str(), sdp.connectionAddress.c_str(), sdp.port);
            mapper_.removeMapping(id);
            return StreamID::null();
        }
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
    ensurePTPClockForDomain(sdp.ptpDomain);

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
        return false;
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
    ++localChanges_;

    // With nothing running there's no clock to agree with any more, so the
    // next stream — whatever grandmaster it names — sets the new one.
    recomputeActiveGrandmaster();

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

    // Only start transmitter if IO is active (a Core Audio client has called StartIO).
    // Otherwise the stream is created dormant and will be started by setIOActive(true).
    if (ioActive_.load()) {
        if (!managed.transmitter->start()) {
            AES67_LOGF("StreamManager::createTxStream: failed to start RTP transmitter for '%s' (%s:%u)",
                       name.c_str(), multicastIP.c_str(), port);
            mapper_.removeMapping(id);
            return StreamID::null();
        }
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
    ensurePTPClockForDomain(sdp.ptpDomain);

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

size_t StreamManager::followAnnounced(std::vector<AnnouncedSession> announced,
                                      SinkFollower::TimePoint now) {
    if (!isAutoSinkFollow()) return 0;

    // Matched and moved under one lock: a controller's patch in between would
    // be undone by what was decided before it.
    std::vector<StreamInfo> moved;
    {
        std::lock_guard<std::mutex> lock(streamsMutex_);
        announced_ = std::move(announced);
        for (auto& [id, s] : streams_) {
            if (s.isTransmit) continue; // only receive sinks follow
            logStrangers(s, announced_);
            if (followSender(id, s, now)) moved.push_back(s.info);
        }
    }

    for (const StreamInfo& info : moved) notifyStreamStatusChanged(info);   // see addStream
    if (!moved.empty()) autoSaveIfEnabled();
    return moved.size();
}

void StreamManager::logStrangers(ManagedStream& managed,
                                 const std::vector<AnnouncedSession>& announced) {
    std::set<std::string> now;
    for (const AnnouncedSession& one : announced) {
        if (evaluateSinkFollow(managed.sdp, one) != SinkFollowDecision::OtherOrigin) continue;
        if (now.insert(one.originAddress).second &&
            managed.strangers.count(one.originAddress) == 0) {
            AES67_LOGF("StreamManager: '%s' is announced by %s and sink '%s' "
                       "follows the one of %s; not re-pointed",
                       one.sessionName.c_str(), one.originAddress.c_str(),
                       managed.sdp.sessionName.c_str(), managed.sdp.originAddress.c_str());
        }
    }
    managed.strangers = std::move(now);
}

bool StreamManager::followSender(const StreamID& id, ManagedStream& managed,
                                 SinkFollower::TimePoint now) {
    const uint64_t localChanges = localChanges_.load();
    for (const SDPSession& next :
         managed.follower.next(managed.sdp, announced_, managed.audio(), now)) {
        const auto refused = std::find_if(
            managed.refused.begin(), managed.refused.end(),
            [&](const ManagedStream::Refused& one) { return isSameDescription(one.session, next); });
        const bool isKnown = refused != managed.refused.end();
        if (isKnown && now - refused->at < kRefusedFor && refused->localChanges == localChanges) {
            continue;
        }

        const SDPSession before = managed.sdp;
        const std::optional<std::string> why = moveReceiver(id, managed, next);
        if (!why) {
            managed.follower.moved(before, managed.sdp, now);
            managed.refused.clear();
            return true;
        }
        if (!isKnown || refused->why != *why) {
            AES67_LOGF("StreamManager: '%s' not re-pointed: %s",
                       managed.sdp.sessionName.c_str(), why->c_str());
        }
        if (isKnown) managed.refused.erase(refused);
        managed.refused.push_back({next, *why, now, localChanges});
        // A sender that goes on changing leaves no more than this behind.
        if (managed.refused.size() > SessionDirectory::kMost) {
            managed.refused.erase(managed.refused.begin());
        }
    }
    return false;
}

bool StreamManager::repointReceiveStream(const StreamID& id, const SDPSession& wanted) {
    std::unique_lock<std::mutex> lock(streamsMutex_);

    const auto it = streams_.find(id);
    if (it == streams_.end() || it->second.isTransmit) return false;
    ManagedStream& managed = it->second;
    const SDPSession before = managed.sdp;
    if (const auto why = moveReceiver(id, managed, wanted)) {
        AES67_LOGF("StreamManager: '%s' not re-pointed: %s", before.sessionName.c_str(),
                   why->c_str());
        return false;
    }
    managed.follower = SinkFollower::pointedByHand(before, managed.sdp, announced_);
    managed.refused.clear();

    const StreamInfo changed = managed.info;
    lock.unlock();   // see addStream

    notifyStreamStatusChanged(changed);
    autoSaveIfEnabled();
    return true;
}

std::optional<std::string> StreamManager::moveReceiver(const StreamID& id, ManagedStream& managed,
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

    if (!sameTransport(managed.sdp, sdp)) {
        std::string error;
        if (!canCarry(sdp, /*isTransmit=*/false, &error, &id)) return error;

        // The address of the interface, again: it may have another one by now.
        // Only what a file asked for; a stream added here listens on them all.
        std::string interfaceIP = managed.networkInterface;
        if (!interfaceIP.empty()) {
            const std::string& setting = managed.networkInterfaceSetting;
            const std::string now = resolveInterface_(setting == "auto" ? "" : setting);
            if (!now.empty()) interfaceIP = now;
        }

        auto receiver = createReceiver(sdp, managed.mapping, managed.jitterBufferDepth, interfaceIP);
        if (ioActive_.load()) {
            // The old one first: both write to the same rings, and a ring has
            // one writer.
            managed.receiver->stop();
            if (!receiver->start()) {
                const bool back = managed.receiver->start();
                return "could not listen at " + sdp.connectionAddress + ":" +
                       std::to_string(sdp.port) +
                       (back ? "; it stays where it was"
                             : ", nor again where it was, so it is silent until "
                               "audio restarts");
            }
        }
        managed.receiver = std::move(receiver);
        managed.networkInterface = interfaceIP;
        AES67_LOGF("StreamManager: sink '%s' re-pointed to %s:%u (%s %u ch @ %u Hz)",
                   sdp.sessionName.c_str(), sdp.connectionAddress.c_str(), sdp.port,
                   sdp.encoding.c_str(), sdp.numChannels, sdp.sampleRate);
    }

    // Also when it already listened there: whose stream it is may have changed,
    // and that is who it follows from here on.
    managed.sdp = sdp;
    managed.strangers.clear();
    describe(managed.info, sdp);
    recomputeActiveGrandmaster();
    ensurePTPClockForDomain(sdp.ptpDomain);
    return std::nullopt;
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
    ++localChanges_;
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

    // PTP lock, when the installation has asked for it. The AES67 Linux
    // daemon makes this unconditional ("audio operations require the PTP
    // slave to achieve locked status"); here it is opt-in, because this
    // driver has carried audio without any PTP at all and switching it on
    // by default could only ever take audio away from a working system.
    if (requirePTPLock_.load(std::memory_order_relaxed) &&
        ptpEnabled_.load(std::memory_order_relaxed) &&
        sdp.ptpDomain >= 0) {
        const auto diag = PTPClockManager::getInstance().getDiagnostics(sdp.ptpDomain);
        if (!diag.isLocked) {
            if (errorOut) {
                *errorOut = "PTP clock for domain " + std::to_string(sdp.ptpDomain) +
                            " is not locked yet — this installation is set to require lock "
                            "before carrying audio";
            }
            return false;
        }
    }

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
    ++localChanges_;

    if (active) {
        AES67_LOGF("StreamManager::setIOActive: Starting %zu stream(s)", streams_.size());
        for (auto& [id, managed] : streams_) {
            if (managed.receiver) {
                managed.receiver->start();
            }
            if (managed.transmitter) {
                managed.transmitter->start();
            }
        }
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
    ++localChanges_;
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
    auto configs = configManager_->loadConfig();
    if (!configs) {
        AES67_LOG("StreamManager: No saved stream configurations found");
        return false;
    }

    AES67_LOGF("StreamManager: Loading %zu saved stream configurations", configs->size());

    // Add each saved stream
    int loadedCount = 0;
    int failedCount = 0;

    for (auto& config : *configs) {
        // Skip disabled streams
        if (!config.enabled) {
            AES67_LOGF("StreamManager: Skipping disabled stream: %s", config.sdp.sessionName.c_str());
            continue;
        }

        // Validate config
        if (!config.isValid()) {
            AES67_LOGF("StreamManager: Invalid stream config: %s", config.sdp.sessionName.c_str());
            failedCount++;
            continue;
        }

        // Check if stream can be added (validate sample rate, channels, etc.)
        // loadSavedStreams() only ever restores RX streams.
        std::string error;
        if (!canAddStream(config.sdp, /*isTransmit=*/false, &error)) {
            AES67_LOGF("StreamManager: Cannot add stream '%s': %s",
                      config.sdp.sessionName.c_str(), error.c_str());
            failedCount++;
            continue;
        }

        // A file from before addStream() named these has the session's "-".
        if (!config.isTransmit && !config.sdp.isNamed()) {
            config.sdp.sessionName = nameFor(config.sdp);
            config.mapping.streamName = config.sdp.sessionName;
        }

        // Generate new StreamID (use the one from saved mapping)
        StreamID id = config.mapping.streamID;

        // Check if stream already exists
        if (streams_.find(id) != streams_.end()) {
            AES67_LOGF("StreamManager: Stream already exists: %s", config.sdp.sessionName.c_str());
            failedCount++;
            continue;
        }

        // Add mapping to mapper
        if (!mapper_.addMapping(config.mapping)) {
            AES67_LOGF("StreamManager: Failed to add mapping for stream: %s",
                      config.sdp.sessionName.c_str());
            failedCount++;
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

        // Create RTP receiver or transmitter (only start if IO is active)
        if (managed.isTransmit) {
            managed.transmitter = createTransmitter(config.sdp, config.mapping, config.networkInterface);
            if (ioActive_.load() && !managed.transmitter->start()) {
                mapper_.removeMapping(id);
                failedCount++;
                continue;
            }
        } else {
            managed.receiver = createReceiver(config.sdp, config.mapping, config.jitterBufferDepth, config.networkInterface);
            if (ioActive_.load() && !managed.receiver->start()) {
                mapper_.removeMapping(id);
                failedCount++;
                continue;
            }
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
        ensurePTPClockForDomain(config.sdp.ptpDomain);

        restored.push_back(streams_[id].info);

        loadedCount++;
        AES67_LOGF("StreamManager: Loaded stream: %s (%s)",
                  config.sdp.sessionName.c_str(),
                  id.toString().c_str());
    }

    AES67_LOGF("StreamManager: Loaded %d streams successfully, %d failed",
              loadedCount, failedCount);

    lock.unlock();
    for (const StreamInfo& info : restored) {
        notifyStreamAdded(info);
    }

    return loadedCount > 0;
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

    // Save to disk
    bool success = configManager_->saveConfig(configs);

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
    // followAnnounced) lets streamsMutex_ go before
    // reaching this -- "see addStream" at each call site -- specifically so a callback and
    // the disk write happen outside the lock. This used to assume the
    // opposite ("we're already holding streamsMutex_") and called
    // saveAllStreamsInternal(), which iterates streams_ with no lock of its
    // own: a second thread (e.g. the SAP listener's
    // followAnnounced()) could be changing the same
    // std::map at the same time. Locking here, once, is what
    // saveAllStreams() already does for the same internal helper.
    if (autoSaveEnabled_) {
        std::lock_guard<std::mutex> lock(streamsMutex_);
        saveAllStreamsInternal();
    }
}

} // namespace AES67
