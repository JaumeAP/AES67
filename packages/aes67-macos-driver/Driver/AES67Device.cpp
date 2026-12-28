//
// AES67Device.cpp
// AES67 macOS Driver - Build #9
// Core Audio device implementation
//

#include "AES67Device.h"
#include "AES67IOHandler.h"
#include "Driver/SDPParser.h"
#include "Driver/DebugLog.h"
#include "Shared/CustomProperties.h"
#include "NetworkEngine/DeviceChannelSettings.h"
#include "NetworkEngine/AmplifierUnitSettings.h"
#include "NetworkEngine/DiscoverySettings.h"
#include "NetworkEngine/NMOSSettings.h"
#include "NetworkEngine/SinkFollow.h"
#include "NetworkEngine/Discovery/SAPToDirectory.h"
#include "NetworkEngine/PTP/PTPMasterSettings.h"
#include "NetworkEngine/NetworkInterfaceDetection.h"
#include "Ravenna/NetworkInterfaces.h"
#include <CoreAudio/AudioServerPlugIn.h>
#include <arpa/inet.h>
#include <algorithm>
#include <iterator>
#include <utility>

namespace AES67 {

namespace {

/// This machine's name, for the registry to show. An empty answer is fine:
/// the label carries the useful half and IS-04 allows it.
std::string localHostname() {
    char name[256] = {0};
    if (::gethostname(name, sizeof(name) - 1) != 0) return {};
    return std::string(name);
}

/// "host:port", the form the settings file takes for a registry that mDNS
/// cannot reach. Anything else is refused rather than half-parsed.
std::optional<NMOSRegistry> parseRegistryOverride(const std::string& text) {
    const size_t colon = text.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= text.size()) {
        return std::nullopt;
    }
    const std::string portText = text.substr(colon + 1);
    errno = 0;
    char* end = nullptr;
    const unsigned long port = std::strtoul(portText.c_str(), &end, 10);
    if (end == portText.c_str() || *end != '\0' || errno == ERANGE) return std::nullopt;
    if (port == 0 || port > 65535) return std::nullopt;

    NMOSRegistry registry;
    registry.host = text.substr(0, colon);
    registry.port = static_cast<uint16_t>(port);
    return registry;
}

} // namespace


// Helper to create initialized ring buffer array
namespace {
    template<size_t... Is>
    auto MakeRingBufferArray(size_t bufferSize, std::index_sequence<Is...>) {
        return std::array<SPSCRingBuffer<float>, sizeof...(Is)>{
            ((void)Is, SPSCRingBuffer<float>(bufferSize))...
        };
    }

    auto MakeRingBufferArray(size_t bufferSize) {
        return MakeRingBufferArray(bufferSize, std::make_index_sequence<AES67Device::kNumChannels>{});
    }
}

AES67Device::AES67Device(const std::shared_ptr<aspl::Context>& context)
    : aspl::Device(context, aspl::DeviceParameters{
        .Name = "AES67 Device",
        .Manufacturer = "AES67 Driver",
        .DeviceUID = "com.aes67.driver.device",
        .ModelUID = "com.aes67.driver.model",
        .CanBeDefault = true,
        .CanBeDefaultForSystemSounds = false,
        // libASPL defaults this to true, which routes output through
        // OnWriteMixedOutput (IORequestHandler's own no-op default) instead
        // of AES67IOHandler::OnWriteClientOutput -- the only method that
        // actually feeds a client's audio into the RTP transmit path.
        // AES67IOHandler overrides the per-client, unmixed callbacks
        // (OnReadClientInput/OnWriteClientOutput), which IORequestHandler.hpp
        // documents as used only when EnableMixing is false. Left at the
        // default, every write silently went nowhere: deterministic total
        // TX audio loss on any normal run, one client, one output stream.
        .EnableMixing = false
    })
    // Initialize ring buffers sized for maximum supported sample rate (384kHz)
    // This ensures buffers are always large enough regardless of sample rate changes
    // Power-of-2 sizing: 384kHz @ 3ms = 1152 samples → 2048 (next power of 2)
    // The input ring has to hold two reads of whatever a client reads at a time
    // as well. RingGuard uses that much of it and no more, so a larger ring is
    // not more latency.
    , inputBuffers_(MakeRingBufferArray(kInputRingFrames))
    , outputBuffers_(MakeRingBufferArray(
          CalculateRingBufferSize(384000.0)))  // Max sample rate
    // Last, because it is declared last: aspl::Storage wants a mutable
    // Context and Object::GetContext() hands out a const one.
    , context_(context)
{
    AES67_LOG("AES67Device constructor: Starting initialization");

    // How many channels are USABLE — not how many are advertised. The
    // device always presents all kNumChannels (128) to Core Audio, both
    // here and in InitializeStreams(); this setting caps how many of them
    // StreamChannelMapper will hand out to streams. Declaring all and using
    // the selected subset avoids reconfiguring the device's stream format,
    // which would only take effect across a Core Audio restart anyway.
    {
        DeviceChannelSettingsManager channelSettingsManager;
        const DeviceChannelSettings channelSettings = channelSettingsManager.load();
        usableRxChannelCount_ = channelSettings.rx.totalChannelCount();
        usableTxChannelCount_ = channelSettings.tx.totalChannelCount();
        AES67_LOGF("AES67Device: RX channel setting = %u + %s = %u usable (%zu always advertised)",
                   channelSettings.rx.channelCount,
                   channelSettings.rx.auxChannelEnabled ? "8 (aux group)" : "0 (no aux)",
                   usableRxChannelCount_,
                   kNumChannels);
        AES67_LOGF("AES67Device: TX channel setting = %u + %s = %u usable (%zu always advertised)",
                   channelSettings.tx.channelCount,
                   channelSettings.tx.auxChannelEnabled ? "8 (aux group)" : "0 (no aux)",
                   usableTxChannelCount_,
                   kNumChannels);
    }

    const Float64 initialSampleRate = currentSampleRate_.load();
    const size_t ringBufferSize = CalculateRingBufferSize(384000.0);
    AES67_LOGF("AES67Device: Initial sample rate = %.0f Hz", initialSampleRate);
    AES67_LOGF("AES67Device: Ring buffer size = %zu samples (sized for max 384kHz)",
               ringBufferSize);
    AES67_LOGF("AES67Device: Buffer latency @ %.0f Hz = %.2f ms",
               initialSampleRate,
               (ringBufferSize * 1000.0) / initialSampleRate);

    // NOTE: Cannot call InitializeStreams() here because shared_from_this()
    // won't work until the shared_ptr is fully constructed
    // InitializeStreams() will be called from Initialize() method

    // The gateway: safe to register now even though streamManager_ doesn't
    // exist until Initialize() runs — the getter lambda below is only
    // invoked later, when a client actually queries the property, and it
    // guards against a null streamManager_ itself.
    RegisterCustomProperty(kPTPDiagnosticsPropertySelector,
        [this]() { return GetPTPDiagnosticsProperty(); });

    // Same for SAP discovery. Registered here for the same reason: the
    // getter is only invoked once a client actually queries, by which time
    // sapListener_ exists (and guards against null anyway).
    RegisterCustomProperty(kDiscoveredSessionsPropertySelector,
        [this]() { return GetDiscoveredSessionsProperty(); });

    // Passive PTP peer observer gateway - lists the Dolby elements present
    // on the network by PTP role. Getter guards against a null observer.
    RegisterCustomProperty(kPtpPeersPropertySelector,
        [this]() { return GetPtpPeersProperty(); });

    // RTCP receiver-report gateway - the second amplifier-detection vector.
    RegisterCustomProperty(kRtcpReceiversPropertySelector,
        [this]() { return GetRtcpReceiversProperty(); });

    AES67_LOG("AES67Device constructor: Basic initialization complete");
}

void AES67Device::Initialize() {
    AES67_LOG("AES67Device::Initialize() called");

    // Once. AES67Plugin calls this immediately after constructing the device
    // and nothing else does today, but a second call built a second pair of
    // streams on top of the first -- two inputs and two outputs on a device
    // that has one of each, which is what Audio MIDI Setup would then show.
    // Found by TestAES67DeviceOffline, which is the first thing ever to call
    // it twice.
    if (initialised_.exchange(true)) {
        AES67_LOG("AES67Device::Initialize() called again — already initialised, ignoring");
        return;
    }

    // Initialize streams
    AES67_LOG("AES67Device: Calling InitializeStreams()");
    InitializeStreams();

    // Create RT-safe interface (compile-time boundary for IO handler)
    // Must be created before InitializeIOHandler() so it can be passed in.
    AES67_LOG("AES67Device: Creating RTSafeStreamInterface");
    rtInterface_ = std::make_unique<RTSafeStreamInterface>(
        inputBuffers_,
        outputBuffers_,
        inputUnderruns_,
        outputUnderruns_,
        ioRunning_
    );
    AES67_LOG("AES67Device: RTSafeStreamInterface created successfully");

    // Initialize IO handler (uses RT-safe interface)
    AES67_LOG("AES67Device: Calling InitializeIOHandler()");
    InitializeIOHandler();

    // Initialize Stream Manager (manages all AES67 network streams)
    AES67_LOG("AES67Device: Creating StreamManager");
    streamManager_ = std::make_unique<StreamManager>(inputBuffers_, outputBuffers_);
    AES67_LOG("AES67Device: StreamManager created successfully");

    // Apply the channel-count setting read in the constructor. Must happen
    // before loadSavedStreams() below, so restored streams are validated
    // against the same ceiling new ones will be.
    streamManager_->setUsableChannelCount(usableRxChannelCount_);
    streamManager_->setUsableTxChannelCount(usableTxChannelCount_);
    AES67_LOGF("AES67Device: StreamManager usable channels set to RX=%u TX=%u",
               usableRxChannelCount_, usableTxChannelCount_);

    // Compatibility profile, likewise before loadSavedStreams(): restored
    // streams face the same profile limits new ones will. Defaults to AES67
    // (no extra restrictions) when nothing has been selected.
    // Kept for the rest of this function: which discovery and session
    // surfaces start below is the profile's to say.
    CompatibilityProfile activeProfile = CompatibilityProfile::forKind(CompatibilityProfileKind::AES67);
    {
        CompatibilityProfileManager profileManager;
        const CompatibilityProfileKind profileKind = profileManager.load();
        streamManager_->setCompatibilityProfile(profileKind);
        activeProfile = CompatibilityProfile::forKind(profileKind);

        // Which unit in a chained Dolby Atmos Connect installation this
        // driver is feeding, translated into the flow-port offset that's
        // the only way the choice shows up on the wire — see
        // StreamManager::setTxFlowPortOffset() and
        // NetworkEngine/AmplifierUnitSettings.h. Clamped to the active
        // profile's own maxUnits so a selection left over from a
        // different profile can't shift ports under one that only ever
        // has a single unit.
        AmplifierUnitSettingsManager unitSettingsManager;
        const AmplifierUnitSettings unitSettings = unitSettingsManager.load();
        const auto& profile = activeProfile;
        const uint32_t unitIndex = std::min(unitSettings.unitIndex, profile.maxUnits);

        // The preceding units' source-port flows — the real sum of their
        // sizes, since a chain may mix 16-, 24- and 32-channel units (each
        // 2/3/4 flows). Unknown positions fall back to this driver's own
        // output width, so an unset chain behaves as the old uniform case.
        const uint32_t flowOffset = AmplifierUnitSettings::flowOffsetForUnit(
            unitSettings.chainUnitChannels, usableTxChannelCount_, unitIndex);
        streamManager_->setTxFlowPortOffset(flowOffset);

        // Playout delay lives in the same settings file.
        const PlayoutDelaySettings delay = unitSettingsManager.loadPlayoutDelay();
        streamManager_->setPlayoutDelaySamples(delay.samples);
        if (delay.samples > 0) {
            AES67_LOGF("AES67Device: Playout delay %u samples", delay.samples);
        }
        AES67_LOGF("AES67Device: Amplifier unit %u of max %u -> TX flow port offset %u",
                   unitIndex, profile.maxUnits, flowOffset);
    }

    // SAP discovery. Listens for other devices' session announcements so
    // ManagerApp can offer them and receive streams can auto-follow a moved
    // source (below); our own sources are announced separately by
    // SAPAnnouncer. Failing to start is not fatal — discovery is a convenience,
    // and a driver that carries audio without it is far better than one
    // that refuses to load because a multicast join failed.
    // What discovery runs: the profile's own routes, widened when the
    // installation has said so (DiscoverySettings). The setting never
    // narrows -- a profile's routes always run -- because a plant that needs
    // to be findable by two ecosystems at once should not have to adopt the
    // media rules of whichever profile happens to speak all three.
    const DiscoverySettings discoverySettings = DiscoverySettingsManager().load();
    const bool runSap = activeProfile.usesSap || discoverySettings.runEveryRoute;
    const bool runDnsSdRtsp = activeProfile.usesDnsSdRtsp || discoverySettings.runEveryRoute;
    const bool runNmos = activeProfile.usesNmos || discoverySettings.runEveryRoute;
    if (discoverySettings.runEveryRoute) {
        AES67_LOGF("AES67Device: discovery override on — SAP, DNS-SD/RTSP and NMOS all run "
                   "regardless of the %s profile", activeProfile.displayName.c_str());
    }

    if (runSap) {
        sapListener_ = std::make_unique<SAPListener>();
        // Auto sink-follow (RAVENNA auto_sinks_update): when a discovered
        // source re-announces with changed transport, re-point any receive
        // stream bound to it. Parsing happens here, off the audio path; the
        // match/re-subscribe is StreamManager's job.
        sapListener_->registerAnnouncementCallback(
            [this](const SAPAnnouncement& a) {
                // Every announcement reaches the one directory, whether or
                // not there is a receive stream to re-point: that list is
                // what the Manager app offers to subscribe to.
                offerAnnouncement(sessionDirectory_, a);

                // A repeat keeps the entry and says nothing new to a stream.
                if (a.isDeletion || a.isRepeat || !streamManager_) return;
                auto parsed = SDPParser::parseString(a.sessionDescription);
                if (!parsed) return;
                if (!isFromItsOrigin(*parsed, a.sourceAddress)) {
                    AES67_LOGF("AES67Device: SAP announcement from %s claims origin '%s' "
                               "— ignored for sink-follow",
                               a.sourceAddress.c_str(), parsed->originAddress.c_str());
                    return;
                }
                streamManager_->updateReceiveStreamsFromAnnouncement(*parsed);
            });

        // Joined on the interface the audio is on, the way RTPSocket joins:
        // INADDR_ANY leaves the choice to the routing table, which on a
        // machine whose audio network is a second interface is the wrong one.
        const std::string sapListenInterface = NetworkInterfaceDetection::detectPTPInterface();
        const std::string sapListenAddress = sapListenInterface.empty()
            ? std::string{}
            : NetworkInterfaceDetection::getInterfaceIPAddress(sapListenInterface);
        if (sapListener_->initialize(sapListenAddress) && sapListener_->start()) {
            AES67_LOG("AES67Device: SAP discovery listening on 224.2.127.254:9875");
        } else {
            AES67_LOG("AES67Device: SAP discovery unavailable — continuing without it");
            sapListener_.reset();
        }
    } else {
        AES67_LOGF("AES67Device: SAP discovery not started: the %s profile does not use SAP", activeProfile.displayName.c_str());
    }

    // mDNS/DNS-SD browsing, alongside SAP rather than instead of it: the
    // two see different halves of a real network. A sender that registers
    // `_rtsp._tcp` but never announces over SAP was invisible to this
    // driver until now (2026-08-31) — that is how Merging's RAVENNA
    // driver publishes sessions, and it is what an AES67 device on a
    // switch with SAP filtered still offers. Same posture as SAP: a
    // failure to start costs discovery, never audio.
    if (runDnsSdRtsp) {
        rtspDiscovery_ = std::make_unique<RTSPSessionDiscovery>(sessionDirectory_);
        if (rtspDiscovery_->start()) {
            AES67_LOG("AES67Device: mDNS discovery browsing _rtsp._tcp, describing what it finds");
        } else {
            AES67_LOG("AES67Device: mDNS discovery unavailable — continuing without it");
            rtspDiscovery_.reset();
        }
    } else {
        AES67_LOGF("AES67Device: DNS-SD browsing not started: the %s profile does not use it", activeProfile.displayName.c_str());
    }

    // SAP announcement of our OWN transmit streams, so remote AES67/Dante
    // receivers can discover and subscribe to what this driver sends.
    // Listening (above) lets us find others; announcing lets others find us.
    // Like discovery, a failure here is not fatal - audio still flows, only
    // auto-discovery of our sources is lost.
    //
    // Announced from the address of the interface the audio leaves by: the
    // SAP header's originating source, and the SDP's o= address, which is
    // half of the identity a receiver keys the flow on (Dante Controller's
    // RtpFlowIdentity is that address plus the session id). Both went out
    // empty -- 0.0.0.0 in the header, "o=- <id> 1 IN IP4 " in the body --
    // because createTxStream() sets no origin and the announcer was
    // initialised without an interface (DanteInteropSim, 2026-09-07).
    if (runSap) {
        const std::string sapInterface = NetworkInterfaceDetection::detectPTPInterface();
        const std::string sapAddress = sapInterface.empty()
            ? std::string{}
            : NetworkInterfaceDetection::getInterfaceIPAddress(sapInterface);
        sapAnnouncer_ = std::make_unique<SAPAnnouncer>();
        if (sapAnnouncer_->initialize(sapAddress) &&
            sapAnnouncer_->start([this, sapAddress]() noexcept {
                // The announcer calls this from its own thread and does not
                // catch: an exception escaping here is std::terminate inside
                // coreaudiod. An announcement round that fails is worth
                // skipping, not worth taking the audio down.
                std::vector<std::string> sdps;
                try {
                    if (!streamManager_) return sdps;
                    for (SDPSession session : streamManager_->getTransmitSessions()) {
                        if (session.originAddress.empty()) session.originAddress = sapAddress;
                        // Ours to describe, so it says which source the group
                        // carries (RFC 4570 sec 3).
                        SDPParser::nameOwnSource(session);
                        std::string sdp = SDPParser::generate(session);
                        if (!sdp.empty()) sdps.push_back(std::move(sdp));
                    }
                } catch (const std::exception& e) {
                    AES67_LOGF("AES67Device: SAP announcement round failed: %s", e.what());
                    sdps.clear();
                }
                return sdps;
            })) {
            AES67_LOG("AES67Device: SAP announcing transmit streams on :9875");
        } else {
            AES67_LOG("AES67Device: SAP announcement unavailable - continuing without it");
            sapAnnouncer_.reset();
        }
    } else {
        AES67_LOGF("AES67Device: SAP announcement not started: the %s profile does not use SAP", activeProfile.displayName.c_str());
    }

    // RTSP DESCRIBE endpoint for our own transmit streams. SAP is a
    // broadcast a receiver has to be listening for at the right moment;
    // DESCRIBE is a question it can ask whenever it likes, and it is how
    // RAVENNA-class gear expects to fetch a session description
    // (2026-08-31). Same non-fatal posture as every other discovery
    // surface here.
    //
    // Port 554 is IANA's and needs root, which a user-space driver does
    // not have: kUnprivilegedRTSPPort is what we actually bind, and it is
    // what the mDNS registration below advertises, so a client that
    // discovers us reaches the right port without assuming the default.
    if (runDnsSdRtsp) {
        rtspServer_ = std::make_unique<RTSPServer>(kUnprivilegedRTSPPort);
        const bool rtspStarted = rtspServer_->start([this]() {
            std::vector<RTSPPublishedStream> published;
            if (!streamManager_) return published;
            for (SDPSession session : streamManager_->getTransmitSessions()) {
                SDPParser::nameOwnSource(session);
                std::string sdp = SDPParser::generate(session);
                if (sdp.empty()) continue;
                // One path per session name, plus "/" for the first stream so
                // a client that asks for the root gets something useful
                // rather than a 404.
                RTSPPublishedStream entry;
                // The path is compared against what a client sends, and the
                // server percent-decodes that before comparing -- so publish
                // the decoded form. A session name with a space ("Studio Mic
                // 1") reaches us as "%20" and matches here.
                entry.path = "/by-name/" + session.sessionName;
                entry.sdp = sdp;
                published.push_back(entry);
                if (published.size() == 1) {
                    RTSPPublishedStream root;
                    root.path = "/";
                    root.sdp = std::move(sdp);
                    published.push_back(std::move(root));
                }
            }
            return published;
        });
        if (rtspStarted) {
            AES67_LOGF("AES67Device: RTSP DESCRIBE serving on :%u", rtspServer_->boundPort());
        } else {
            AES67_LOG("AES67Device: RTSP server unavailable - continuing without it");
            rtspServer_.reset();
        }
    } else {
        AES67_LOGF("AES67Device: RTSP DESCRIBE not served: the %s profile does not use it", activeProfile.displayName.c_str());
    }

    // NMOS. The node -- IS-04 Node API, IS-05 Connection API, and the mDNS
    // advertisement that lets a controller find them -- runs whenever the
    // device does: it is what makes this Mac one more device a controller
    // can route, and a RAVENNA card does the same without asking.
    // Registering with a registry is separate and stays opt-in: it puts
    // this machine in whatever reads the plant's registry, which is a
    // decision somebody makes rather than something a driver starts doing
    // on its own.
    if (runNmos) {
        NMOSSettingsManager nmosSettingsManager;
        NMOSSettings nmosSettings = nmosSettingsManager.load();

        // The node id has to be the same across restarts, or every restart
        // looks like a new device. Where it is kept is not a free choice: an
        // AudioServerPlugIn is sandboxed and may write nowhere but the
        // system's cache and temporary directories, and this code runs inside
        // coreaudiod. Writing the settings file from here -- which is what it
        // used to do -- is asking the sandbox for something it does not owe
        // us, and it worked only because the file happened to be writable.
        //
        // The host's own storage is what Apple offers instead. The settings
        // file is still READ, because the label and the registry override are
        // the Manager app's to write; only the id is kept here.
        storage_ = std::make_shared<aspl::Storage>(context_);
        if (nmosSettings.nodeId.empty()) {
            static constexpr const char* kNodeIdKey = "nmos.nodeId";
            auto [stored, ok] = storage_->ReadString(kNodeIdKey);
            if (ok && !stored.empty()) {
                nmosSettings.nodeId = stored;
            } else {
                nmosSettings.nodeId = NMOSSettingsManager::generateNodeId();
                if (!storage_->WriteString(kNodeIdKey, nmosSettings.nodeId)) {
                    AES67_LOG("AES67Device: NMOS node id could not be stored; "
                              "it will differ after a restart");
                }
            }
        }
        nmosNodeId_ = nmosSettings.nodeId;
        if (nmosNodeId_.empty()) {
            // Empty means the generator returned nothing, which it does not,
            // or that something above changed. Serving a node under an empty
            // id is worse than serving none: nmosIdFor() answers "" for
            // every IS-05 resource while the Node API derives its own ids
            // from the same empty string, so a controller sees a node
            // whose senders and receivers it cannot address.
            AES67_LOG("AES67Device: no NMOS node id could be persisted - node not served");
        } else {
            // The address the node is reached at: the interface the audio
            // uses, as an IP rather than a hostname, so a controller on the
            // segment needs no resolver to follow the hrefs.
            const std::string nodeInterface = NetworkInterfaceDetection::detectPTPInterface();
            const std::string nodeAddress = nodeInterface.empty()
                ? std::string{}
                : NetworkInterfaceDetection::getInterfaceIPAddress(nodeInterface);
            const std::string apiHost = nodeAddress.empty() ? localHostname() : nodeAddress;

            NMOSNodeInfo node;
            node.id = nmosNodeId_;
            node.hostname = localHostname();
            node.label = nmosSettings.label.empty()
                             ? ("AES67 macOS Driver on " + node.hostname)
                             : nmosSettings.label;
            // The interface the streams use, which IS-04 makes the node
            // publish and every sender and receiver bind to by name. A
            // controller works out which devices can reach each other from
            // exactly that, and resources bound to nothing looked unreachable.
            node.interfaceName = nodeInterface;
            if (!nodeInterface.empty()) {
                if (const auto mac = Ravenna::macAddressOf(nodeInterface)) {
                    node.interfaceMac = *mac;
                }
            }

            // IS-05. Bound to an ephemeral port: this is a user-space driver
            // and the port it gets is what it advertises.
            connectionServer_ = std::make_unique<ConnectionAPIServer>(0);
            nodeRouter_ = std::make_unique<NodeAPIRouter>(
                node, std::string{}, [this] { return nmosSenderResources(); },
                [this] { return nmosReceiverResources(); });
            connectionServer_->setFallbackRouter(
                [this](const std::string& method, const std::string& path, const std::string&) {
                    return nodeRouter_->route(method, path);
                });
            const bool connectionStarted = connectionServer_->start(
                [this] { return connectionSenders(); },
                [this] { return connectionReceivers(); },
                [this](const std::string& id, const ConnectionPatch& patch) {
                    return applyConnectionPatch(id, patch);
                },
                [this](const std::string& id, const ConnectionPatch& patch) {
                    return applySenderConnectionPatch(id, patch);
                });
            if (connectionStarted) {
                const std::string controlHref = connectionServer_->controlHref(apiHost);
                node.apiHost = apiHost;
                node.apiPort = connectionServer_->boundPort();
                node.href = "http://" + apiHost + ":" + std::to_string(node.apiPort) + "/";
                // The router had to exist before start() so the first request
                // finds it; the port it now names is the one the server got.
                nodeRouter_->setEndpoint(apiHost, node.apiPort, controlHref);
                AES67_LOGF("AES67Device: NMOS node API and IS-05 connection API on %s:%u",
                           apiHost.c_str(), connectionServer_->boundPort());

                // mDNS, so a controller browsing the link finds the node. The
                // SRV name is <host>.local: whatever gethostname() returns,
                // minus any domain it carries.
                std::string shortHost = node.hostname.substr(0, node.hostname.find('.'));
                if (shortHost.empty()) shortHost = "aes67";
                uint32_t addressV4 = 0;
                {
                    struct in_addr parsed{};
                    if (!nodeAddress.empty() && ::inet_aton(nodeAddress.c_str(), &parsed) == 1) {
                        addressV4 = ntohl(parsed.s_addr);
                    }
                }
                if (!nodeInterface.empty() && addressV4 != 0) {
                    nodeAdvertiser_ = std::make_unique<NodeAdvertiser>();
                    std::string error;
                    if (!nodeAdvertiser_->start(nodeInterface,
                                                nodeAdvertisement(node.label, shortHost + ".local",
                                                                  addressV4,
                                                                  connectionServer_->boundPort()),
                                                error)) {
                        AES67_LOGF("AES67Device: NMOS node not advertised over mDNS: %s",
                                   error.c_str());
                        nodeAdvertiser_.reset();
                    } else {
                        AES67_LOGF("AES67Device: NMOS node advertised as \"%s\" on %s",
                                   node.label.c_str(), nodeInterface.c_str());
                    }
                } else {
                    AES67_LOG("AES67Device: no interface address - NMOS node not advertised");
                }
            } else {
                AES67_LOG("AES67Device: IS-05 connection API unavailable - node not served");
                connectionServer_.reset();
                nodeRouter_.reset();
            }

            // A stream added, removed or changed in place (pointed at another
            // sender, mapped to other channels) changes what the node
            // describes: the Node API's versions move, and the registry, when
            // there is one, is told from its own thread.
            //
            // Lock order. These callbacks call NodeAPIRouter::touch(), which
            // takes the router's mutex, and route() holds that same mutex
            // while its listers ask StreamManager for the streams and so
            // take StreamManager's. Two mutexes taken in opposite orders is
            // a deadlock everywhere except here: StreamManager releases its
            // own mutex before it invokes these callbacks (StreamManager.cpp),
            // so the router mutex is never taken with StreamManager's held.
            // Anything that starts notifying under that lock breaks this.
            const auto streamsChanged = [this](const StreamInfo&) {
                if (nodeRouter_) nodeRouter_->touch();
                requestNMOSSync();
            };
            streamManager_->setStreamAddedCallback(streamsChanged);
            streamManager_->setStreamRemovedCallback(streamsChanged);
            streamManager_->setStreamStatusCallback(streamsChanged);

            if (nmosSettings.enabled) {
                nmosClient_ = std::make_unique<NMOSRegistrationClient>(node);
                // One version for both copies of every resource. The Node API
                // stamps it and the registry is told the same, so what a
                // controller reads in the two places is one resource and not
                // two that keep superseding each other.
                if (nodeRouter_) {
                    NodeAPIRouter* router = nodeRouter_.get();
                    nmosClient_->useVersionFrom([router](int64_t& seconds, int32_t& nanos) {
                        router->version(seconds, nanos);
                    });
                }
                // A registry that forgot the node, or one a failover reached
                // that never knew it, gets the node back from the client and
                // nothing else; the sync thread posts the rest.
                nmosClient_->onRegisteredAgain([this] { requestNMOSSync(); });

                std::optional<NMOSRegistry> registry;
                if (!nmosSettings.registryOverride.empty()) {
                    registry = parseRegistryOverride(nmosSettings.registryOverride);
                    if (!registry.has_value()) {
                        AES67_LOGF("AES67Device: NMOS registry override '%s' is not host:port",
                                   nmosSettings.registryOverride.c_str());
                    }
                } else {
                    registry = nmosClient_->discoverRegistry();
                }

                if (registry.has_value() && nmosClient_->registerWith(*registry)) {
                    nmosClient_->startHeartbeats();
                    AES67_LOGF("AES67Device: registered with the NMOS registry at %s:%u as %s",
                               registry->host.c_str(), registry->port, node.id.c_str());
                    {
                        std::lock_guard<std::mutex> lock(nmosSyncMutex_);
                        nmosSyncRunning_ = true;
                    }
                    nmosSyncThread_ = std::thread([this] {
                        for (;;) {
                            {
                                std::unique_lock<std::mutex> lock(nmosSyncMutex_);
                                nmosSyncSignal_.wait(lock, [this] {
                                    return nmosSyncRequested_ || !nmosSyncRunning_;
                                });
                                if (!nmosSyncRunning_) return;
                                nmosSyncRequested_ = false;
                            }
                            syncNMOSResources();
                        }
                    });
                    requestNMOSSync();
                } else {
                    if (registry.has_value()) {
                        AES67_LOGF("AES67Device: the NMOS registry at %s:%u did not take the node: %s",
                                   registry->host.c_str(), registry->port,
                                   nmosClient_->lastRefusal().c_str());
                    }
                    AES67_LOG("AES67Device: no NMOS registry registered with - continuing without it");
                    nmosClient_.reset();
                }
            }
        }
    } else {
        AES67_LOGF("AES67Device: NMOS node not served: the %s profile does not use NMOS", activeProfile.displayName.c_str());
    }

    // Passive PTP peer observer: watches PTP traffic to list which Dolby
    // elements are on the network (see PTPPeerObserver / GetPtpPeersProperty).
    // Independent of our own PTP role and, like SAP discovery, non-fatal if it
    // can't start. Uses the default interface (empty) for now.
    ptpPeerObserver_ = std::make_unique<PTPPeerObserver>();
    if (ptpPeerObserver_->start("")) {
        AES67_LOG("AES67Device: PTP peer observer watching 319/320");
    } else {
        AES67_LOG("AES67Device: PTP peer observer unavailable - continuing without it");
        ptpPeerObserver_.reset();
    }

    // RTCP receiver monitor: listens on the RTCP port (RTP destination + 1) of
    // each transmit stream to count the receivers of what this driver sends —
    // the second amplifier-detection vector, for gear that emits RTCP. Passive
    // and non-fatal, like the others.
    rtcpMonitor_ = std::make_unique<RTCPMonitor>();
    if (rtcpMonitor_->start([this]() {
            std::vector<RTCPMonitor::Endpoint> eps;
            if (!streamManager_) return eps;
            for (const auto& session : streamManager_->getTransmitSessions()) {
                if (session.connectionAddress.empty()) continue;
                RTCPMonitor::Endpoint e;
                e.multicastIp = session.connectionAddress;
                e.rtcpPort = static_cast<uint16_t>(session.port + 1); // RTP dest + 1
                eps.push_back(e);
            }
            return eps;
        })) {
        AES67_LOG("AES67Device: RTCP receiver monitor started");
    } else {
        AES67_LOG("AES67Device: RTCP receiver monitor unavailable - continuing without it");
        rtcpMonitor_.reset();
    }

    // PTP. Off unless the installation has asked for it — see
    // StreamManager::setPTPEnabled() for why that default is what it is.
    {
        PTPMasterSettingsManager ptpSettingsManager;
        const PTPMasterSettings ptpSettings = ptpSettingsManager.load();
        streamManager_->setRequirePTPLock(ptpSettings.requireLock);
        streamManager_->setPTPEnabled(ptpSettings.ptpEnabled);
        AES67_LOGF("AES67Device: PTP %s (require lock: %s)",
                   ptpSettings.ptpEnabled ? "enabled" : "disabled",
                   ptpSettings.requireLock ? "yes" : "no");
    }

    // Set device sample rate in StreamManager
    streamManager_->setDeviceSampleRate(currentSampleRate_.load());
    AES67_LOGF("AES67Device: StreamManager sample rate set to %.0f Hz", currentSampleRate_.load());

    // Load saved stream configurations from disk
    AES67_LOG("AES67Device: Attempting to load saved stream configurations");
    const bool neverSaved = !streamManager_->hasSavedFile();
    streamManager_->loadSavedStreams();

    // Test streams for initial testing, on a machine that has never saved any.
    // Adding one saves the file, so a file that is there is left alone though
    // nothing came of it: the user removed every stream, or this start could
    // not use them, or could not read them.
    if (neverSaved) {
        // Create test RX stream (Network → Core Audio) on channels 0-7
        AES67_LOG("AES67Device: No saved streams found, adding test RX stream (239.1.1.1:5004, 8ch @ 48kHz)");
        SDPSession testSDP;
        testSDP.sessionName = "Test AES67 Stream";
        testSDP.sessionInfo = "Hard-coded test stream for driver development";
        testSDP.connectionAddress = "239.1.1.1";  // AES67 multicast range
        testSDP.port = 5004;
        testSDP.numChannels = 8;
        testSDP.sampleRate = 48000.0;
        testSDP.encoding = "L24";
        testSDP.payloadType = 97;
        testSDP.ptimeUs = 1000;  // 1 ms packets (48 samples @ 48kHz)
        testSDP.framecount = 48;
        testSDP.ptpDomain = 0;
        testSDP.sessionID = 123456;
        testSDP.sessionVersion = 1;
        testSDP.sourceAddress = "0.0.0.0";

        StreamID testStreamID = streamManager_->addStream(testSDP);
        if (!testStreamID.isNull()) {
            AES67_LOG("AES67Device: Test RX stream added successfully");
            AES67_LOGF("AES67Device: Test RX stream ID: %s", testStreamID.toString().c_str());
        } else {
            AES67_LOG("AES67Device: WARNING - Failed to add test RX stream");
        }

        // Create test TX stream (Core Audio → Network) on channels 8-15
        // Uses a different multicast group (239.1.1.2) to avoid confusion with RX
        AES67_LOG("AES67Device: Adding test TX stream (239.1.1.2:5004, 8ch @ 48kHz, channels 8-15)");
        ChannelMapping txMapping;
        txMapping.streamChannelCount = 8;
        txMapping.deviceChannelStart = 8;   // Channels 8-15 (non-overlapping with RX 0-7)
        txMapping.deviceChannelCount = 8;

        StreamID txStreamID = streamManager_->createTxStream(
            "Test AES67 TX Stream",
            "239.1.1.2",   // Different multicast group from RX (239.1.1.1)
            5004,
            8,
            txMapping
        );
        if (!txStreamID.isNull()) {
            AES67_LOG("AES67Device: Test TX stream added successfully");
            AES67_LOGF("AES67Device: Test TX stream ID: %s", txStreamID.toString().c_str());
        } else {
            AES67_LOG("AES67Device: WARNING - Failed to add test TX stream");
        }
    }

    AES67_LOG("AES67Device::Initialize() complete");
}

std::string AES67Device::nmosIdFor(const std::string& prefix, const std::string& name) const {
    if (nmosNodeId_.empty()) return {};
    return NMOSRegistrationClient::deriveId(nmosNodeId_, prefix + ":" + name);
}

std::vector<ConnectionSender> AES67Device::connectionSenders() {
    std::vector<ConnectionSender> senders;
    if (!streamManager_) return senders;

    for (SDPSession sdp : streamManager_->getTransmitSessions()) {
        SDPParser::nameOwnSource(sdp);
        ConnectionSender sender;
        sender.id = nmosIdFor("sender", sdp.sessionName);
        sender.label = sdp.sessionName;
        sender.multicastAddress = sdp.connectionAddress;
        sender.port = sdp.port;
        sender.sourceAddress = sdp.originAddress;
        // The same description the RTSP server hands out, so a controller
        // that fetches it here and a receiver that asks for it there get
        // the same stream.
        sender.sdp = SDPParser::generate(sdp);
        senders.push_back(std::move(sender));
    }
    return senders;
}

bool AES67Device::applySenderConnectionPatch(const std::string& senderId,
                                             const ConnectionPatch& patch) {
    if (!streamManager_) return false;

    // Which transmit stream this id names.
    const std::vector<SDPSession> sessions = streamManager_->getTransmitSessions();
    const auto match = std::find_if(sessions.begin(), sessions.end(),
                                    [&](const SDPSession& sdp) {
                                        return nmosIdFor("sender", sdp.sessionName) == senderId;
                                    });

    SDPSession current;
    ChannelMapping stoppedMapping;
    uint16_t stoppedSourcePort = 0;
    bool wasStopped = false;
    if (match != sessions.end()) {
        current = *match;
    } else {
        // A sender this driver stopped when a controller asked it to. It is
        // still a sender -- it is simply not transmitting -- and starting it
        // again is what the next patch is for.
        std::lock_guard<std::mutex> lock(stoppedSendersMutex_);
        const auto stopped = stoppedSenders_.find(senderId);
        if (stopped == stoppedSenders_.end()) return false;
        current = stopped->second.sdp;
        stoppedMapping = stopped->second.mapping;
        stoppedSourcePort = stopped->second.sourcePort;
        wasStopped = true;
    }

    if (!patch.activateImmediate) return false;

    // master_enable false stops the sender. A stream that is not there is
    // what the controller asked for, so saying yes to that is honest.
    const std::vector<StreamInfo> active = streamManager_->getActiveStreams();
    const auto running = std::find_if(active.begin(), active.end(),
                                      [&](const StreamInfo& info) {
                                          return info.name == current.sessionName;
                                      });
    if (patch.masterEnable.has_value() && !*patch.masterEnable) {
        if (running == active.end()) return true;   // already stopped
        // Remembered before it goes, so the same sender can be started again
        // at the same place: removing the stream takes it out of
        // getTransmitSessions(), and a sender the API can no longer see is a
        // crosspoint that can be switched off once and never on.
        {
            std::lock_guard<std::mutex> lock(stoppedSendersMutex_);
            StoppedSender stopped;
            stopped.sdp = current;
            if (const auto mapping = streamManager_->getMapping(running->id)) {
                stopped.mapping = *mapping;
            }
            stopped.sourcePort = streamManager_->getSourcePort(running->id).value_or(0);
            stoppedSenders_[senderId] = stopped;
        }
        return streamManager_->removeStream(running->id);
    }

    // Where it should transmit now. A transport file is a description of the
    // destination as much as of the format, so its connection address and
    // media port are taken; the transport params override either.
    std::string address = current.connectionAddress;
    uint16_t port = current.port;
    if (patch.transportFile.has_value()) {
        const auto parsed = SDPParser::parseString(*patch.transportFile);
        if (!parsed) return false;
        if (!parsed->connectionAddress.empty()) address = parsed->connectionAddress;
        if (parsed->port != 0) port = parsed->port;
    }
    if (patch.multicastAddress.has_value() && !patch.multicastAddress->empty()) {
        address = *patch.multicastAddress;
    }
    if (patch.port.has_value()) port = *patch.port;

    if (!wasStopped && address == current.connectionAddress && port == current.port) {
        return true;   // already transmitting where it was asked to
    }

    // Re-addressing is remove and re-create: a transmitter's socket carries
    // its destination, and the flow builder is what knows how a profile
    // addresses one. Under Dolby that is the whole point of patching a
    // SENDER at all -- an Atmos Connect receiver has no control protocol, its
    // address and destination port are fixed by its manual, and the per-flow
    // SOURCE ports are what identify the flows. Nothing can be patched onto
    // that device; the only end a controller can configure is this one.
    ChannelMapping wantedMapping = stoppedMapping;
    if (!wasStopped) {
        const auto mapping = streamManager_->getMapping(running->id);
        if (!mapping) return false;
        wantedMapping = *mapping;
    }
    const uint16_t channels = current.numChannels;
    const std::string name = current.sessionName;

    // Read BEFORE removeStream() erases the entry this asks about. It used to
    // be read after, where it was always nullopt and .value_or(0) handed
    // createTxStream an ephemeral source port -- which is precisely the thing
    // the comment below says must be preserved, since under the Dolby scheme
    // the source port is what identifies a flow.
    const uint16_t sourcePort = wasStopped
        ? stoppedSourcePort
        : streamManager_->getSourcePort(running->id).value_or(0);

    // The clock goes on while the sender is neither here nor there: a new one
    // would have to lock again before it sends.
    const auto sameClock = streamManager_->holdClocks();

    if (!wasStopped && !streamManager_->removeStream(running->id)) return false;

    // createTxStream, not createTxStreamFlows: this is ONE flow, and the flow
    // builder numbers the flows it creates from zero. Re-addressing flow 2 of
    // four through it gave that flow flow 0's source port, which under the
    // Dolby scheme -- where the source port is what identifies a flow --
    // collided with the flow still running beside it. The source port is the
    // one this flow already had, read above while the stream still existed.
    const StreamID createdId = streamManager_->createTxStream(
        name, address, port, channels, wantedMapping, sourcePort);
    const std::vector<StreamID> created =
        createdId.isNull() ? std::vector<StreamID>{} : std::vector<StreamID>{createdId};

    if (!created.empty() && wasStopped) {
        std::lock_guard<std::mutex> lock(stoppedSendersMutex_);
        stoppedSenders_.erase(senderId);
    }
    if (created.empty()) {
        AES67_LOGF("AES67Device: sender '%s' could not be re-addressed to %s:%u — "
                   "it is now down", name.c_str(), address.c_str(), port);
        return false;
    }

    AES67_LOGF("AES67Device: controller re-addressed sender '%s' to %s:%u (%u channels, %zu flow%s)",
               name.c_str(), address.c_str(), port, channels, created.size(),
               created.size() == 1 ? "" : "s");
    return true;
}

bool AES67Device::subscribeSpareReceiver(const std::string& receiverId,
                                         const ConnectionPatch& patch) {
    // Nothing to disconnect: a free receiver is already taking nothing, and
    // saying yes is what the controller asked for.
    if (patch.masterEnable.has_value() && !*patch.masterEnable) return true;
    if (!patch.activateImmediate) return false;

    // Subscribing needs the description: transport parameters alone would
    // move an address this receiver does not have.
    if (!patch.transportFile.has_value()) return false;
    const auto described = patchedReceiver(SDPSession{}, patch);
    if (!described) return false;
    SDPSession wanted = *described;

    // Channels assigned automatically: the controller says which stream, the
    // device says where it lands, and StreamManager persists both -- so the
    // subscription is still there after this machine restarts.
    const StreamID id = streamManager_->addStream(wanted);
    if (id.isNull()) return false;

    // What the stream is called, which its receiver id is made from: not
    // always what its session said.
    if (const auto added = streamManager_->getStreamInfo(id)) wanted.sessionName = added->name;

    if (patch.senderId.has_value()) {
        std::lock_guard<std::mutex> lock(receiverSenderIdsMutex_);
        receiverSenderIds_[nmosIdFor("receiver", wanted.sessionName)] = *patch.senderId;
        // The free receiver's own id stops meaning anything the moment it is
        // taking something: what the controller sees next is the stream.
        receiverSenderIds_.erase(receiverId);
    }

    AES67_LOGF("AES67Device: controller subscribed '%s' at %s:%u through a free receiver",
               wanted.sessionName.c_str(), wanted.connectionAddress.c_str(), wanted.port);
    return true;
}

std::string AES67Device::spareReceiverName(size_t index) {
    return "Free receiver " + std::to_string(index + 1);
}

std::vector<ConnectionReceiver> AES67Device::connectionReceivers() {
    std::vector<ConnectionReceiver> receivers;
    if (!streamManager_) return receivers;

    for (const SDPSession& sdp : streamManager_->getReceiveSessions()) {
        ConnectionReceiver receiver;
        receiver.id = nmosIdFor("receiver", sdp.sessionName);
        receiver.label = sdp.sessionName;
        receiver.multicastAddress = sdp.connectionAddress;
        receiver.port = sdp.port;
        // The sender's description, with the sender's name: a controller that
        // changes one parameter hands the file back.
        SDPSession sent = sdp;
        sent.sessionName = nameOfSender(sdp);
        receiver.sdp = SDPParser::generateReceived(sent);
        receiver.sourceChosen = sdp.sourceChosen;
        {
            // Whose stream this is: kept from the patch that pointed the
            // receiver here, because the stream itself carries an address
            // and no sender id.
            std::lock_guard<std::mutex> lock(receiverSenderIdsMutex_);
            const auto known = receiverSenderIds_.find(receiver.id);
            if (known != receiverSenderIds_.end()) receiver.senderId = known->second;
        }
        receivers.push_back(std::move(receiver));
    }

    // Receivers that are taking nothing yet. Without them this node
    // advertises only the streams it already has, so a controller can move a
    // subscription and never make one -- and a machine with no streams at all
    // offers nothing to route onto, which is the state every machine starts
    // in. NMOS receivers are a device's capability, not a list of what it
    // happens to be doing.
    for (size_t index = 0; index < kSpareReceiverCount; ++index) {
        const std::string name = spareReceiverName(index);
        ConnectionReceiver receiver;
        receiver.id = nmosIdFor("receiver", name);
        receiver.label = name;
        // Taking nothing, which IS-05 says as master_enable false: a receiver
        // that claims to be enabled with no transport file is describing a
        // state it cannot be in.
        receiver.enabled = false;
        receivers.push_back(std::move(receiver));
    }
    return receivers;
}

bool AES67Device::applyConnectionPatch(const std::string& receiverId,
                                       const ConnectionPatch& patch) {
    if (!streamManager_) return false;

    // Which of our receive streams this id names. The ids are derived from
    // the session name, so this is the same walk the listing does.
    const auto streams = streamManager_->getReceiveStreams();
    const auto match = std::find_if(streams.begin(), streams.end(), [&](const auto& stream) {
        return nmosIdFor("receiver", stream.second.sessionName) == receiverId;
    });
    if (match == streams.end()) {
        // Not one of the streams that exist: it may be one of the free
        // receivers, which is how a controller subscribes a machine that is
        // taking nothing yet.
        for (size_t index = 0; index < kSpareReceiverCount; ++index) {
            if (nmosIdFor("receiver", spareReceiverName(index)) != receiverId) continue;
            return subscribeSpareReceiver(receiverId, patch);
        }
        return false;
    }
    const StreamID& targetId = match->first;
    const SDPSession& target = match->second;

    // A patch with no activation is staged and not applied. This driver
    // keeps no staged state, so saying yes to it would be a promise it
    // cannot keep on the next GET.
    if (!patch.activateImmediate) return false;

    // master_enable false is a controller disconnecting the receiver.
    if (patch.masterEnable.has_value() && !*patch.masterEnable) {
        {
            std::lock_guard<std::mutex> lock(receiverSenderIdsMutex_);
            receiverSenderIds_.erase(receiverId);
        }
        // One that is gone by now is what the controller asked for too.
        streamManager_->removeStream(targetId);
        return true;
    }

    const auto wanted = patchedReceiver(target, patch);
    if (!wanted) return false;

    // Re-pointing goes through the same path SAP's sink-follow uses, which
    // preserves the device-channel mapping and refuses a channel-count
    // change for the reason recorded there. The sink keeps its own name: what
    // changes is where it listens, not which receiver it is. One that is
    // already where the patch puts it has been given what was asked for, and
    // is the new sender's from here on.
    const bool repointed = streamManager_->repointReceiveStream(targetId, *wanted);

    // Remember whose sender this is, so `active` can name it. Only once
    // the re-point took: recording an id for a patch that failed would
    // report a connection that was never made.
    if (repointed && patch.senderId.has_value() && !patch.senderId->empty()) {
        std::lock_guard<std::mutex> lock(receiverSenderIdsMutex_);
        receiverSenderIds_[receiverId] = *patch.senderId;
    }
    return repointed;
}

void AES67Device::requestNMOSSync() {
    {
        std::lock_guard<std::mutex> lock(nmosSyncMutex_);
        if (!nmosSyncRunning_) return;
        nmosSyncRequested_ = true;
    }
    nmosSyncSignal_.notify_one();
}

std::vector<NMOSSenderResource> AES67Device::nmosSenderResources() {
    std::vector<NMOSSenderResource> senders;
    if (!streamManager_) return senders;
    for (const SDPSession& sdp : streamManager_->getTransmitSessions()) {
        NMOSSenderResource sender;
        sender.name = sdp.sessionName;
        sender.description = sdp.sessionInfo;
        sender.multicastAddress = sdp.connectionAddress;
        sender.port = sdp.port;
        sender.sourceAddress = sdp.originAddress;
        sender.sampleRate = static_cast<uint32_t>(sdp.sampleRate);
        sender.channels = sdp.numChannels;
        sender.encoding = sdp.encoding.empty() ? "L24" : sdp.encoding;
        // IS-05's real master_enable and receiver_id when there is a
        // Connection API to ask; otherwise this keeps its default of
        // "subscribed", which is what every sender answered before this
        // was read from anywhere. A stream existing in StreamManager is not
        // the same fact as a controller having left it switched on.
        if (connectionServer_) {
            const ConnectionActiveState state =
                connectionServer_->senderActiveState(nmosIdFor("sender", sdp.sessionName));
            if (state.exists) {
                sender.masterEnable = state.masterEnable;
                sender.subscribedReceiverId = state.peerId;
            }
        }
        senders.push_back(std::move(sender));
    }
    return senders;
}

std::vector<NMOSReceiverResource> AES67Device::nmosReceiverResources() {
    std::vector<NMOSReceiverResource> receivers;
    if (!streamManager_) return receivers;
    for (const SDPSession& sdp : streamManager_->getReceiveSessions()) {
        NMOSReceiverResource receiver;
        receiver.name = sdp.sessionName;
        receiver.description = sdp.sessionInfo;
        receiver.subscribedMulticastAddress = sdp.connectionAddress;
        // One that waits for a PTP lock as well: IS-04 and IS-05 have no word
        // for it, and what a controller set up is active, silent or not.
        //
        // A receive stream that exists is a receiver that is taking
        // something -- the fallback answer when there is no Connection API
        // to ask, and `active` in its own right for a caller that only
        // wants to know whether a stream exists at all.
        receiver.active = true;
        receiver.masterEnable = true;
        // IS-05's real master_enable and sender_id, once there is somewhere
        // to read them. A receive stream can exist and still have been
        // switched off by a controller without being torn down; `active`
        // above cannot see that.
        if (connectionServer_) {
            const ConnectionActiveState state =
                connectionServer_->receiverActiveState(nmosIdFor("receiver", sdp.sessionName));
            if (state.exists) {
                receiver.masterEnable = state.masterEnable;
                receiver.subscribedSenderId = state.peerId;
            }
        }
        receivers.push_back(std::move(receiver));
    }

    // And the free ones, so a controller sees somewhere to put a stream on a
    // machine that is taking nothing yet.
    for (size_t index = 0; index < kSpareReceiverCount; ++index) {
        NMOSReceiverResource receiver;
        receiver.name = spareReceiverName(index);
        receiver.description = "Not subscribed: patch a transport file here to subscribe";
        receiver.active = false;
        receivers.push_back(std::move(receiver));
    }
    return receivers;
}

void AES67Device::syncNMOSResources() {
    if (!nmosClient_ || !streamManager_) return;
    const std::vector<NMOSSenderResource> senders = nmosSenderResources();
    const std::vector<NMOSReceiverResource> receivers = nmosReceiverResources();

    // The control href names the port the connection server actually got.
    // Empty when it could not start, which leaves the device advertising
    // no control rather than one nobody can reach.
    std::string controlHref;
    if (connectionServer_) controlHref = connectionServer_->controlHref(localHostname());

    if (!nmosClient_->syncResources(senders, receivers, controlHref)) {
        AES67_LOG("AES67Device: the NMOS registry did not take every resource");
    }
}

AES67Device::~AES67Device() {
    // Before anything else: tell the IO handler the storage is going away, and
    // take it off the HAL.
    //
    // ioRunning_ is what AES67IOHandler checks before it touches the ring
    // buffers. It used to be cleared on the LAST line of this destructor,
    // which is after every member it protects has already been destroyed, and
    // nothing read it anyway.
    //
    // SetIOHandler(nullptr) is the other half, and the one that matters most:
    // aspl::Device holds a shared_ptr to the handler in its own base
    // subobject, which is destroyed only after every derived member, so the
    // handler stayed registered with the HAL while the buffers it reads were
    // freed. Passing nullptr swaps in libASPL's no-op handler and drops that
    // reference here, where the storage is still alive.
    ioRunning_.store(false);
    SetIOHandler(std::shared_ptr<aspl::IORequestHandler>{});

    // And the stream callbacks, for the same reason the subsystems below are
    // stopped here: the lambda installed on streamManager_ reaches nodeRouter_
    // and nmosSyncMutex_, which are declared after it and so are destroyed
    // first. ~StreamManager clears these itself now, but it raises one per
    // open stream and the members it would reach are still alive at this
    // point, which is the only moment clearing them is free.
    // Its thread that starts the streams that waited for a lock calls them too.
    if (streamManager_) {
        streamManager_->stopLockWatch();
        streamManager_->setStreamAddedCallback(nullptr);
        streamManager_->setStreamRemovedCallback(nullptr);
        streamManager_->setStreamStatusCallback(nullptr);
    }

    // Stop announcing first: its sender thread calls back into streamManager_,
    // which must still be alive (it is - declared before the announcer, so
    // destroyed after it - but stop promptly regardless).
    if (sapAnnouncer_) sapAnnouncer_->stop();
    if (ptpPeerObserver_) ptpPeerObserver_->stop();
    if (rtcpMonitor_) rtcpMonitor_->stop();
    // Same reason as the observers above: the browser's thread can call
    // back, so it stops before anything it might reach is torn down.
    // Both discoverers stopped before anything they write into goes away.
    if (sapListener_) sapListener_->stop();
    if (rtspDiscovery_) rtspDiscovery_->stop();
    if (rtspServer_) rtspServer_->stop();
    // Telling the registry beats leaving it to time us out: a controller
    // showing a node that is gone is worse than one showing nothing.
    {
        std::lock_guard<std::mutex> lock(nmosSyncMutex_);
        nmosSyncRunning_ = false;
    }
    nmosSyncSignal_.notify_all();
    if (nmosSyncThread_.joinable()) nmosSyncThread_.join();
    if (nodeAdvertiser_) nodeAdvertiser_->stop();
    if (connectionServer_) connectionServer_->stop();
    if (nmosClient_) {
        nmosClient_->stop();
        nmosClient_->unregister();
    }
    // Deactivate streams directly rather than calling StopIO() (which requires
    // framework context). This is safe in the destructor.
    if (inputStream_) {
        inputStream_->SetIsActive(false);
    }
    if (outputStream_) {
        outputStream_->SetIsActive(false);
    }
    ioRunning_.store(false);
}

void AES67Device::InitializeStreams() {
    AES67_LOG("InitializeStreams: Creating input stream (Network → Core Audio)");
    // Create input stream (Network → Core Audio)
    aspl::StreamParameters inputParams;
    inputParams.Direction = aspl::Direction::Input;
    inputParams.StartingChannel = 1;
    inputParams.Format.mSampleRate = currentSampleRate_.load();
    inputParams.Format.mFormatID = kAudioFormatLinearPCM;
    inputParams.Format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    inputParams.Format.mBitsPerChannel = 32;
    inputParams.Format.mChannelsPerFrame = kNumChannels;
    inputParams.Format.mBytesPerFrame = kNumChannels * sizeof(float);
    inputParams.Format.mFramesPerPacket = 1;
    inputParams.Format.mBytesPerPacket = inputParams.Format.mBytesPerFrame;

    AES67_LOGF("InitializeStreams: Input stream - %u channels @ %.0f Hz",
               kNumChannels, currentSampleRate_.load());

    inputStream_ = std::make_shared<aspl::Stream>(
        GetContext(),
        std::static_pointer_cast<aspl::Device>(shared_from_this()),
        inputParams
    );
    AES67_LOG("InitializeStreams: Input stream created, adding to device");
    AddStreamAsync(inputStream_);
    AES67_LOG("InitializeStreams: Input stream added successfully");

    // Create output stream (Core Audio → Network)
    AES67_LOG("InitializeStreams: Creating output stream (Core Audio → Network)");
    aspl::StreamParameters outputParams;
    outputParams.Direction = aspl::Direction::Output;
    outputParams.StartingChannel = 1;
    outputParams.Format.mSampleRate = currentSampleRate_.load();
    outputParams.Format.mFormatID = kAudioFormatLinearPCM;
    outputParams.Format.mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagIsPacked;
    outputParams.Format.mBitsPerChannel = 32;
    outputParams.Format.mChannelsPerFrame = kNumChannels;
    outputParams.Format.mBytesPerFrame = kNumChannels * sizeof(float);
    outputParams.Format.mFramesPerPacket = 1;
    outputParams.Format.mBytesPerPacket = outputParams.Format.mBytesPerFrame;

    AES67_LOGF("InitializeStreams: Output stream - %u channels @ %.0f Hz",
               kNumChannels, currentSampleRate_.load());

    outputStream_ = std::make_shared<aspl::Stream>(
        GetContext(),
        std::static_pointer_cast<aspl::Device>(shared_from_this()),
        outputParams
    );
    AES67_LOG("InitializeStreams: Output stream created, adding to device");
    AddStreamAsync(outputStream_);
    AES67_LOG("InitializeStreams: Output stream added successfully");

    AES67_LOG("InitializeStreams: Complete");
}

void AES67Device::InitializeIOHandler() {
    AES67_LOG("InitializeIOHandler: Creating AES67IOHandler with RTSafeStreamInterface");
    ioHandler_ = std::make_shared<AES67IOHandler>(
        *rtInterface_,
        kNumChannels,           // Cache channel count for RT-safe access
        sizeof(Float32)         // Cache bytes per sample for RT-safe access
    );
    AES67_LOG("InitializeIOHandler: IOHandler created successfully");

    // Register IO handler with device
    AES67_LOG("InitializeIOHandler: Registering IOHandler with device");
    SetIOHandler(ioHandler_);
    AES67_LOG("InitializeIOHandler: Complete");
}

Float64 AES67Device::GetSampleRate() const {
    return currentSampleRate_.load();
}

OSStatus AES67Device::SetSampleRate(Float64 sampleRate) {
    // Validate sample rate
    const bool isValid = std::any_of(
        kSupportedSampleRates.begin(), kSupportedSampleRates.end(),
        [sampleRate](auto validRate) { return std::abs(sampleRate - validRate) < 0.1; });

    if (!isValid) {
        return kAudioHardwareUnsupportedOperationError;
    }

    // Check if IO is running - sample rate cannot be changed during IO
    if (ioRunning_.load()) {
        AES67_LOG("SetSampleRate: ERROR - Cannot change sample rate while IO is running");
        return kAudioHardwareBadObjectError;
    }

    // Log the sample rate change
    AES67_LOGF("SetSampleRate: Changing from %.0f Hz to %.0f Hz",
               currentSampleRate_.load(), sampleRate);

    const size_t ringBufferSize = outputBuffers_[0].capacity();
    AES67_LOGF("SetSampleRate: Ring buffer size = %zu samples (%.2f ms @ %.0f Hz)",
               ringBufferSize,
               (ringBufferSize * 1000.0) / sampleRate,
               sampleRate);

    // Check if buffer size would need to change (for diagnostic purposes)
    const size_t idealBufferSize = CalculateRingBufferSize(sampleRate);
    if (idealBufferSize != ringBufferSize) {
        AES67_LOGF("SetSampleRate: NOTE - Ideal buffer size for %.0f Hz would be %zu samples",
                   sampleRate, idealBufferSize);
        AES67_LOG("SetSampleRate: Using fixed buffer sized for maximum sample rate (384kHz)");
    }

    // Update current sample rate
    currentSampleRate_.store(sampleRate);

    // Update StreamManager's sample rate
    if (streamManager_) {
        streamManager_->setDeviceSampleRate(sampleRate);
        AES67_LOG("SetSampleRate: StreamManager sample rate updated");
    }

    // Update stream formats
    if (inputStream_) {
        auto format = inputStream_->GetPhysicalFormat();
        format.mSampleRate = sampleRate;
        inputStream_->SetPhysicalFormatAsync(format);
    }
    if (outputStream_) {
        auto format = outputStream_->GetPhysicalFormat();
        format.mSampleRate = sampleRate;
        outputStream_->SetPhysicalFormatAsync(format);
    }

    AES67_LOG("SetSampleRate: Complete");

    return kAudioHardwareNoError;
}

std::vector<AudioValueRange> AES67Device::GetAvailableSampleRates() const {
    std::vector<AudioValueRange> ranges;
    ranges.reserve(kSupportedSampleRates.size());
    std::transform(kSupportedSampleRates.begin(), kSupportedSampleRates.end(),
                   std::back_inserter(ranges),
                   [](auto rate) { return AudioValueRange{rate, rate}; });
    return ranges;
}

UInt32 AES67Device::GetBufferSize() const {
    return currentBufferSize_.load();
}

OSStatus AES67Device::SetBufferSize(UInt32 bufferSize) {
    // Validate buffer size
    const bool isValid = std::any_of(
        kSupportedBufferSizes.begin(), kSupportedBufferSizes.end(),
        [bufferSize](auto validSize) { return bufferSize == validSize; });

    if (!isValid) {
        return kAudioHardwareUnsupportedOperationError;
    }

    // Update current buffer size
    currentBufferSize_.store(bufferSize);

    return kAudioHardwareNoError;
}

std::vector<UInt32> AES67Device::GetAvailableBufferSizes() const {
    return std::vector<UInt32>(kSupportedBufferSizes.begin(), kSupportedBufferSizes.end());
}

std::string AES67Device::GetDeviceName() const {
    return "AES67 Device";
}

std::string AES67Device::GetDeviceManufacturer() const {
    return "AES67 Driver";
}

std::string AES67Device::GetDeviceUID() const {
    return "com.aes67.driver.device";
}

OSStatus AES67Device::StartIOImpl(UInt32 clientID, UInt32 startCount) {
    // startCount == 0 means first client starting IO (device transitions to running)
    if (startCount == 0) {
        // Activate streams
        if (inputStream_) {
            inputStream_->SetIsActive(true);
        }
        if (outputStream_) {
            outputStream_->SetIsActive(true);
        }

        ioRunning_.store(true);

        // Start RTP network threads now that a client needs audio
        if (streamManager_) {
            streamManager_->setIOActive(true);
        }
    }

    return aspl::Device::StartIOImpl(clientID, startCount);
}

OSStatus AES67Device::StopIOImpl(UInt32 clientID, UInt32 startCount) {
    // startCount == 0 means last client stopped IO (device transitions to not running)
    if (startCount == 0) {
        // Deactivate streams
        if (inputStream_) {
            inputStream_->SetIsActive(false);
        }
        if (outputStream_) {
            outputStream_->SetIsActive(false);
        }

        // Stop RTP network threads — no client needs audio anymore
        if (streamManager_) {
            streamManager_->setIOActive(false);
        }

        ioRunning_.store(false);
    }

    return aspl::Device::StopIOImpl(clientID, startCount);
}

void AES67Device::ResetStatistics() {
    inputUnderruns_.store(0);
    outputUnderruns_.store(0);
}

namespace {

void SetCFString(CFMutableDictionaryRef dict, const char* key, const std::string& value) {
    CFStringRef keyRef = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    CFStringRef valueRef = CFStringCreateWithCString(kCFAllocatorDefault, value.c_str(), kCFStringEncodingUTF8);
    if (keyRef && valueRef) CFDictionarySetValue(dict, keyRef, valueRef);
    if (keyRef) CFRelease(keyRef);
    if (valueRef) CFRelease(valueRef);
}

void SetCFInt64(CFMutableDictionaryRef dict, const char* key, int64_t value) {
    CFStringRef keyRef = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    CFNumberRef valueRef = CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value);
    if (keyRef && valueRef) CFDictionarySetValue(dict, keyRef, valueRef);
    if (keyRef) CFRelease(keyRef);
    if (valueRef) CFRelease(valueRef);
}

void SetCFBool(CFMutableDictionaryRef dict, const char* key, bool value) {
    CFStringRef keyRef = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    if (keyRef) CFDictionarySetValue(dict, keyRef, value ? kCFBooleanTrue : kCFBooleanFalse);
    if (keyRef) CFRelease(keyRef);
}

void SetCFStrings(CFMutableDictionaryRef dict, const char* key,
                  const std::vector<std::string>& values) {
    CFStringRef keyRef = CFStringCreateWithCString(kCFAllocatorDefault, key, kCFStringEncodingUTF8);
    CFMutableArrayRef array = CFArrayCreateMutable(kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    if (keyRef && array) {
        for (const std::string& value : values) {
            CFStringRef text =
                CFStringCreateWithCString(kCFAllocatorDefault, value.c_str(), kCFStringEncodingUTF8);
            if (!text) continue;
            CFArrayAppendValue(array, text);
            CFRelease(text);
        }
        CFDictionarySetValue(dict, keyRef, array);
    }
    if (keyRef) CFRelease(keyRef);
    if (array) CFRelease(array);
}

} // namespace

CFPropertyListRef AES67Device::GetPTPDiagnosticsProperty() const {
    // Queried off the real-time thread (custom properties are non-RT,
    // "Invoked by HAL on non-realtime thread" per aspl::Object) — safe to
    // go through StreamManager/PTPClockManager's own mutexes here.
    PTPDiagnostics diag;
    std::vector<std::string> waiting;
    if (streamManager_) {
        diag = streamManager_->getPTPDiagnostics();
        for (const StreamInfo& info : streamManager_->getActiveStreams()) {
            if (info.waitingForLock) waiting.push_back(info.name);
        }
    }
    // else: streamManager_ not created yet (queried before Initialize()) —
    // diag stays at PTPDiagnostics{}'s honest defaults (disconnected).

    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (!dict) return nullptr;

    SetCFBool(dict, kPTPDiagKeyIsConnected, diag.isConnected);
    SetCFBool(dict, kPTPDiagKeyIsLocked, diag.isLocked);
    SetCFString(dict, kPTPDiagKeyMasterClockID, diag.masterClockID);
    SetCFInt64(dict, kPTPDiagKeyClockClass, diag.clockClass);
    SetCFInt64(dict, kPTPDiagKeyClockAccuracy, diag.clockAccuracy);
    SetCFInt64(dict, kPTPDiagKeyOffsetNs, diag.offsetNs);
    // Left out while it is not known, which is not the same as zero.
    if (diag.offsetStdDev) {
        SetCFInt64(dict, kPTPDiagKeyOffsetDeviationNs, static_cast<int64_t>(*diag.offsetStdDev));
    }
    SetCFInt64(dict, kPTPDiagKeyCurrentDomain, diag.currentDomain);
    SetCFString(dict, kPTPDiagKeyRole, diag.role == PTPDiagnostics::Role::Master ? "master" : "slave");
    SetCFBool(dict, kPTPDiagKeyEverWasMaster, diag.everWasMaster);
    SetCFBool(dict, kPTPDiagKeyHasCompetitor, diag.hasCompetitor);
    SetCFInt64(dict, kPTPDiagKeyCompetitorPriority1, diag.competitorPriority1);
    SetCFInt64(dict, kPTPDiagKeyCompetitorPriority2, diag.competitorPriority2);
    SetCFInt64(dict, kPTPDiagKeySyncMessagesReceived, diag.syncMessagesReceived);
    SetCFInt64(dict, kPTPDiagKeyAnnounceMessagesReceived, diag.announceMessagesReceived);
    SetCFStrings(dict, kPTPDiagKeyWaitingStreams, waiting);

    return dict; // +1 from CFDictionaryCreateMutable — caller CFReleases, per RegisterCustomProperty's contract
}

CFPropertyListRef AES67Device::GetDiscoveredSessionsProperty() const {
    // Non-RT, like the diagnostics property — SessionDirectory takes its own
    // mutex, and sessions() sweeps what has gone quiet as it reads, so what
    // comes back is what is actually still on the network.
    CFMutableArrayRef array = CFArrayCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    if (!array) return nullptr;

    for (const auto& session : sessionDirectory_.sessions()) {
        CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
            kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (!dict) continue;

        SetCFString(dict, kSessionKeyName, session.sessionName);
        SetCFString(dict, kSessionKeySourceAddress, session.sourceAddress);
        SetCFString(dict, kSessionKeyMulticastAddress, session.multicastAddress);
        SetCFInt64(dict, kSessionKeyPort, session.port);
        SetCFInt64(dict, kSessionKeyPtpDomain, session.ptpDomain);
        // The full SDP, so ManagerApp can add the stream without having to
        // re-derive anything the announcer already told us.
        SetCFString(dict, kSessionKeySDP, session.sessionDescription);

        // How it was found, in the order it was first heard by each route.
        // One session can carry both: gear that announces AND registers is
        // common, and the app says so rather than showing it twice.
        CFMutableArrayRef sources = CFArrayCreateMutable(
            kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
        if (sources) {
            for (DiscoverySource source : session.sources) {
                CFStringRef name = CFStringCreateWithCString(
                    kCFAllocatorDefault, discoverySourceName(source), kCFStringEncodingUTF8);
                if (name) {
                    CFArrayAppendValue(sources, name);
                    CFRelease(name);
                }
            }
            CFStringRef key = CFStringCreateWithCString(
                kCFAllocatorDefault, kSessionKeySources, kCFStringEncodingUTF8);
            if (key) {
                CFDictionarySetValue(dict, key, sources);
                CFRelease(key);
            }
            CFRelease(sources);
        }

        CFArrayAppendValue(array, dict);
        CFRelease(dict); // array retains it
    }

    return array; // +1 — caller CFReleases, per RegisterCustomProperty's contract
}

CFPropertyListRef AES67Device::GetPtpPeersProperty() const {
    // Non-RT: PTPPeerObserver::peers() takes its own lock and sweeps expired
    // peers as it reads, so the array reflects who is actually still on the
    // PTP network right now.
    CFMutableArrayRef array = CFArrayCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    if (!array) return nullptr;

    if (!ptpPeerObserver_) {
        return array; // observer unavailable — an empty list, not a failure
    }

    for (const auto& peer : ptpPeerObserver_->peers()) {
        CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
            kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (!dict) continue;

        // A function rather than a switch into a variable: every role is
        // named, and a value that was assigned before the switch and never
        // read was the analyser's way of saying so.
        const char* roleStr = [&]() -> const char* {
            switch (peer.role()) {
                case PTPPeerRole::Master: return "master";
                case PTPPeerRole::Slave:  return "slave";
                case PTPPeerRole::Mixed:  return "mixed";
                case PTPPeerRole::Unknown: break;
            }
            return "unknown";
        }();

        SetCFString(dict, kPeerKeyClockId, peer.clockIdString());
        SetCFString(dict, kPeerKeyOui, peer.ouiString());
        SetCFString(dict, kPeerKeyRole, roleStr);
        SetCFString(dict, kPeerKeySourceIp, peer.sourceIp);
        SetCFInt64(dict, kPeerKeyDomain, peer.domain);
        SetCFInt64(dict, kPeerKeyMessageCount, static_cast<int64_t>(peer.messageCount));

        CFArrayAppendValue(array, dict);
        CFRelease(dict); // array retains it
    }

    return array; // +1 — caller CFReleases, per RegisterCustomProperty's contract
}

CFPropertyListRef AES67Device::GetRtcpReceiversProperty() const {
    CFMutableArrayRef array = CFArrayCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeArrayCallBacks);
    if (!array) return nullptr;
    if (!rtcpMonitor_) {
        return array; // monitor unavailable — empty list, not a failure
    }
    for (const auto& r : rtcpMonitor_->reporters()) {
        CFMutableDictionaryRef dict = CFDictionaryCreateMutable(
            kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (!dict) continue;
        SetCFInt64(dict, kRcvrKeySSRC, static_cast<int64_t>(r.ssrc));
        SetCFString(dict, kRcvrKeySourceIp, r.sourceIp);
        SetCFString(dict, kRcvrKeyCname, r.cname);
        SetCFInt64(dict, kRcvrKeyPacketCount, static_cast<int64_t>(r.packetCount));
        CFArrayAppendValue(array, dict);
        CFRelease(dict);
    }
    return array;
}

OSStatus AES67Device::OnSetSampleRate(Float64 sampleRate) {
    return SetSampleRate(sampleRate);
}

OSStatus AES67Device::OnSetBufferSize(UInt32 bufferSize) {
    return SetBufferSize(bufferSize);
}

size_t AES67Device::CalculateRingBufferSize(Float64 sampleRate, double latencyMs) {
    // Calculate ring buffer size for desired latency
    // Formula: samples = (sampleRate × latencyMs) / 1000
    //
    // Examples (with 3ms latency):
    //   48kHz @ 3ms = 144 samples → 256 (rounded to power of 2)
    //   96kHz @ 3ms = 288 samples → 512
    //   192kHz @ 3ms = 576 samples → 1024
    //   384kHz @ 3ms = 1152 samples → 2048
    //
    // Minimum 3ms buffer provides adequate tolerance for:
    // - Network jitter (typical: 0.5-1ms)
    // - Processing delays (typical: 0.5-1ms)
    // - Scheduling variations (typical: 0.5-1ms)
    //
    // The size is a power of two because it keeps the numbers round and the
    // growth predictable, not because the ring buffer masks with it: the
    // internal size is capacity+1, sentinel included, so it never is one. See
    // SPSCRingBuffer::wrap.

    // Calculate minimum size based on latency requirement
    const size_t minSize = static_cast<size_t>(
        (sampleRate * latencyMs) / 1000.0
    );

    // Round up to the next power of two.
    size_t size = 1;
    while (size < minSize) {
        size <<= 1;
    }

    // Enforce absolute minimum (512 samples = 10.6ms @ 48kHz, 1.3ms @ 384kHz)
    constexpr size_t kMinRingBufferSize = 512;

    // Enforce maximum to prevent excessive memory (8192 samples = 21.3ms @ 384kHz)
    // At 128 channels × 4 bytes/sample: 8192 × 128 × 4 = 4MB per buffer direction
    constexpr size_t kMaxRingBufferSize = 8192;

    size = std::max(size, kMinRingBufferSize);
    size = std::min(size, kMaxRingBufferSize);

    return size;
}

void AES67Device::ResizeRingBuffers(Float64 sampleRate) {
    // IMPORTANT: Ring buffers cannot be resized after construction because
    // SPSCRingBuffer has deleted copy/move assignment operators.
    //
    // The ring buffers are sized based on sample rate at construction time.
    // If sample rate needs to change significantly (requiring different buffer size),
    // the device must be torn down and recreated.
    //
    // Current approach: Ring buffers are sized for worst-case (highest sample rate)
    // to avoid needing to resize. The buffer size calculation uses power-of-2 sizing,
    // so adjacent sample rates often share the same buffer size:
    //   - 44.1/48 kHz → 512 samples
    //   - 88.2/96 kHz → 512 samples
    //   - 176.4/192 kHz → 1024 samples
    //   - 352.8/384 kHz → 2048 samples
    //
    // This function logs a warning if sample rate change requires buffer resize.

    const size_t newSize = CalculateRingBufferSize(sampleRate);
    const size_t currentSize = outputBuffers_[0].capacity();  // The input's is fixed

    if (newSize != currentSize) {
        AES67_LOGF("ResizeRingBuffers: WARNING - Sample rate change from %.0f Hz to %.0f Hz",
                   currentSampleRate_.load(), sampleRate);
        AES67_LOGF("ResizeRingBuffers: Would require buffer resize: %zu → %zu samples",
                   currentSize, newSize);
        AES67_LOG("ResizeRingBuffers: Ring buffers CANNOT be resized after construction");
        AES67_LOG("ResizeRingBuffers: Continuing with existing buffer size - may cause underruns");
    }
}

} // namespace AES67
