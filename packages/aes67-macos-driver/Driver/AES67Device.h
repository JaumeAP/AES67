//
// AES67Device.h
// AES67 macOS Driver - Build #1
// Core Audio device implementation using libASPL
// 128-channel input/output AudioServerPlugIn
//

#pragma once

#include "Shared/Types.h"
#include "Shared/RingBuffer.hpp"
#include "NetworkEngine/StreamManager.h"
#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/Discovery/RTSPSessionDiscovery.h"
#include "NetworkEngine/Discovery/SessionDirectory.h"
#include "NetworkEngine/Discovery/ConnectionAPIServer.h"
#include "NetworkEngine/Discovery/NMOSRegistrationClient.h"
#include "NetworkEngine/Discovery/NodeAPIRouter.h"
#include "NetworkEngine/Discovery/NodeAdvertiser.h"
#include "NetworkEngine/Discovery/RTSPServer.h"
#include "NetworkEngine/Discovery/SAPAnnouncer.h"
#include "NetworkEngine/PTP/PTPPeerObserver.h"
#include "NetworkEngine/Discovery/RTCPMonitor.h"
#include "NetworkEngine/RTSafeStreamInterface.h"
#include <aspl/Device.hpp>
#include <aspl/Storage.hpp>
#include <aspl/Stream.hpp>
#include <aspl/Context.hpp>
#include <memory>
#include <array>
#include <atomic>
#include <condition_variable>
#include <map>
#include <thread>
#include <mutex>

namespace AES67 {

class AES67IOHandler;

//
// AES67 Audio Device
//
// 128-channel bidirectional Core Audio device
// Integrates with macOS Core Audio via AudioServerPlugIn (libASPL)
//
class AES67Device : public aspl::Device {
public:
    /// Capacity of the RT ring buffer arrays — fixed at compile time, never
    /// resized. The number of channels actually advertised to Core Audio is
    /// activeChannelCount_ (see GetInputChannelCount), which is <= this and
    /// comes from DeviceChannelSettings.
    static constexpr size_t kNumChannels = 128;

    /// The RTSP port this driver actually binds. Not IANA's 554: that is
    /// privileged, and this driver runs in user space with no root to
    /// borrow (2026-08-31). Chosen in the registered range, above
    /// anything the audio path uses, and advertised by mDNS so a client
    /// that discovers us never has to assume the default.
    static constexpr uint16_t kUnprivilegedRTSPPort = 8554;

    // Supported sample rates
    static constexpr std::array<Float64, 8> kSupportedSampleRates = {
        44100.0, 48000.0, 88200.0, 96000.0,
        176400.0, 192000.0, 352800.0, 384000.0
    };

    // Supported buffer sizes (in samples)
    static constexpr std::array<UInt32, 8> kSupportedBufferSizes = {
        16, 32, 48, 64, 128, 192, 288, 480
    };

    /// Frames of each input channel's ring: two reads of 4096. The list above
    /// does not bound what a client reads at a time, which is its own choice.
    static constexpr size_t kInputRingFrames = 8192;

    //
    // Constructor
    //
    explicit AES67Device(const std::shared_ptr<aspl::Context>& context);

    ~AES67Device() override;

    // Initialize device (must be called after construction)
    void Initialize();

    //
    // Device Configuration
    //

    // Get/Set sample rate
    Float64 GetSampleRate() const;
    OSStatus SetSampleRate(Float64 sampleRate);

    // Get available sample rates
    std::vector<AudioValueRange> GetAvailableSampleRates() const override;

    // Get/Set buffer size
    UInt32 GetBufferSize() const;
    OSStatus SetBufferSize(UInt32 bufferSize);

    // Get available buffer sizes
    std::vector<UInt32> GetAvailableBufferSizes() const;

    //
    // Device Information
    //

    std::string GetDeviceName() const;
    std::string GetDeviceManufacturer() const;
    std::string GetDeviceUID() const override;

    // Channels exposed to Core Audio: always all of them. What the user's
    // channel-count settings narrow is usableRxChannelCount_/
    // usableTxChannelCount_ below, i.e. how many the stream mapper will
    // actually hand out, per direction.
    UInt32 GetInputChannelCount() const { return kNumChannels; }
    UInt32 GetOutputChannelCount() const { return kNumChannels; }

    /// Channels the mapper may assign to RX streams, from the persisted
    /// DeviceChannelSettings.rx. <= kNumChannels; the rest stay advertised
    /// but unused.
    UInt32 GetUsableRxChannelCount() const { return usableRxChannelCount_; }

    /// Same as above, for TX streams / DeviceChannelSettings.tx.
    UInt32 GetUsableTxChannelCount() const { return usableTxChannelCount_; }

    //
    // Stream Access
    //

    // Get input/output streams
    std::shared_ptr<aspl::Stream> GetInputStream() const { return inputStream_; }
    std::shared_ptr<aspl::Stream> GetOutputStream() const { return outputStream_; }

    //
    // Ring Buffer Access (for NetworkEngine)
    //

    using DeviceChannelBuffers = std::array<SPSCRingBuffer<float>, kNumChannels>;

    DeviceChannelBuffers& GetInputBuffers() { return inputBuffers_; }
    DeviceChannelBuffers& GetOutputBuffers() { return outputBuffers_; }

    //
    // RT-Safe Interface Access
    //

    // Returns the RT-safe interface for use by AES67IOHandler.
    // The interface is created during Initialize() and is valid for the
    // lifetime of this device. Only pass this to RT-safe code paths.
    RTSafeStreamInterface* GetRTInterface() { return rtInterface_.get(); }
    const RTSafeStreamInterface* GetRTInterface() const { return rtInterface_.get(); }

    //
    // Stream Manager Access
    //

    StreamManager* GetStreamManager() { return streamManager_.get(); }
    const StreamManager* GetStreamManager() const { return streamManager_.get(); }

    //
    // Control
    //

    // Start/Stop IO (overrides from aspl::Device)
    OSStatus StartIOImpl(UInt32 clientID, UInt32 startCount) override;
    OSStatus StopIOImpl(UInt32 clientID, UInt32 startCount) override;

    //
    // Statistics
    //

    uint64_t GetInputUnderrunCount() const { return inputUnderruns_.load(); }
    uint64_t GetOutputUnderrunCount() const { return outputUnderruns_.load(); }
    void ResetStatistics();

private:
    // Internal handlers
    OSStatus OnSetSampleRate(Float64 sampleRate);
    OSStatus OnSetBufferSize(UInt32 bufferSize);

    // The gateway: backs the kPTPDiagnosticsPropertySelector custom
    // property (Shared/CustomProperties.h), registered on `this` in the
    // constructor via RegisterCustomProperty(). Any process — ManagerApp,
    // in practice — can AudioObjectGetPropertyData() this device's ID and
    // read live PTP state, no other channel needed: that's what a custom
    // AudioObject property already is, cross-process, for free.
    CFPropertyListRef GetPTPDiagnosticsProperty() const;

    /// Sessions currently being announced over SAP, as a CFArray of
    /// CFDictionaries — see Shared/CustomProperties.h. Same gateway
    /// mechanism as the diagnostics property above.
    CFPropertyListRef GetDiscoveredSessionsProperty() const;

    /// Backs kPtpPeersPropertySelector: a CFArray of CFDictionaries, one per
    /// distinct PTP clock identity currently seen (PTPPeerObserver). Lets
    /// ManagerApp list the Dolby elements present by role. Same gateway
    /// mechanism as the two above.
    CFPropertyListRef GetPtpPeersProperty() const;

    /// Backs kRtcpReceiversPropertySelector: a CFArray of CFDictionaries, one
    /// per distinct receiver that has sent an RTCP report on a transmit
    /// stream (RTCPMonitor) - the second amplifier-detection vector.
    CFPropertyListRef GetRtcpReceiversProperty() const;

    // Initialize streams and IO handler
    void InitializeStreams();
    void InitializeIOHandler();

    /// Gives the stream manager its PTP settings and the streams the host had.
    /// Before anything that can change a stream from outside is started.
    void LoadStreams();

    // Calculate optimal ring buffer size based on sample rate
    // Returns size for desired latency (default: 3ms for network jitter tolerance)
    // Result is rounded up to a power of two
    static size_t CalculateRingBufferSize(Float64 sampleRate, double latencyMs = 3.0);

    // Ring buffers for audio data
    // Network threads write to input buffers, read from output buffers
    // Core Audio thread reads from input buffers, writes to output buffers
    DeviceChannelBuffers inputBuffers_;   // Network → CoreAudio
    DeviceChannelBuffers outputBuffers_;  // CoreAudio → Network

    // Streams
    std::shared_ptr<aspl::Stream> inputStream_;
    std::shared_ptr<aspl::Stream> outputStream_;

    // RT-safe interface (compile-time boundary for IO handler)
    // Created during Initialize(), references inputBuffers_/outputBuffers_/atomics
    //
    // Declared BEFORE ioHandler_, which holds a reference to it: members are
    // destroyed in reverse order, so this outlives the handler rather than
    // dying under it. Both are after inputBuffers_/outputBuffers_ for the same
    // reason. Ordering alone is not the whole guard -- aspl::Device keeps a
    // shared_ptr to the handler in its own base subobject, destroyed after
    // every member here -- which is why ~AES67Device also clears ioRunning_
    // and calls SetIOHandler(nullptr) before anything is torn down.
    std::unique_ptr<RTSafeStreamInterface> rtInterface_;

    // IO Handler
    std::shared_ptr<AES67IOHandler> ioHandler_;

    // Stream Manager (manages all AES67 network streams)
    std::unique_ptr<StreamManager> streamManager_;

    /// Every session on the network, however it was found: what SAP
    /// announces and what registers `_rtsp._tcp` and describes itself over
    /// RTSP, merged by the session's own identity. This is what the
    /// discovery gateway publishes, so the Manager app sees one list
    /// instead of the SAP half.
    SessionDirectory sessionDirectory_;

    // Declared BEFORE the discoverers that write into it: members are
    // destroyed in reverse order, so this outlives them. It used to be
    // declared after sapListener_, whose receive thread is not stopped by the
    // destructor and whose callback calls offer() -- an announcement arriving
    // while coreaudiod tore the device down wrote into a destroyed mutex.

    // SAP discovery. Runs for the driver's whole life once Initialize()
    // starts it — passive listening only, it announces nothing.
    std::unique_ptr<SAPListener> sapListener_;
    /// mDNS/DNS-SD browsing plus the DESCRIBE that turns a service into a
    /// session — the discovery half SAP does not cover. Declared next to
    /// sapListener_ so both are destroyed before streamManager_, which
    /// their callbacks reach into (2026-08-31).
    std::unique_ptr<RTSPSessionDiscovery> rtspDiscovery_;
    /// Serves our own transmit streams' SDP over RTSP DESCRIBE, the
    /// complement of the browsing above: discovery is only half useful
    /// if nobody can ask US for a description (2026-08-31).
    std::unique_ptr<RTSPServer> rtspServer_;
    std::unique_ptr<SAPAnnouncer> sapAnnouncer_;
    /// Registers this driver with an NMOS registry, when the installation
    /// has asked for it (NMOSSettings::enabled, off by default). Nothing
    /// about the audio path depends on it: a plant with a registry gets
    /// this driver in its inventory, a plant without one is unaffected.
    std::unique_ptr<NMOSRegistrationClient> nmosClient_;
    /// The IS-05 Connection API, which is what turns the registry entry
    /// from something a controller can look at into something it can
    /// patch. Bound to an ephemeral port and advertised in the device's
    /// controls.
    std::unique_ptr<ConnectionAPIServer> connectionServer_;
    /// The IS-04 Node API, on the Connection API's port, and the mDNS
    /// advertisement that lets a controller find it. Both run whenever the
    /// device does; registering with a registry (nmosClient_) is separate.
    std::unique_ptr<NodeAPIRouter> nodeRouter_;
    std::unique_ptr<NodeAdvertiser> nodeAdvertiser_;
    /// The registry is told about the streams from here, on a thread of
    /// its own, and never from a stream callback: describing the streams
    /// means asking StreamManager for them, which takes StreamManager's
    /// mutex, and a registry PUT is a network round trip to hold it
    /// across. The callbacks only set a flag. They do run with that mutex
    /// released -- StreamManager unlocks before it notifies -- so the
    /// thread is about not blocking the stream that just changed, not
    /// about re-entering a lock.
    std::thread nmosSyncThread_;
    std::mutex nmosSyncMutex_;
    std::condition_variable nmosSyncSignal_;
    bool nmosSyncRequested_{false};
    bool nmosSyncRunning_{false};

    /// Describes the current streams to the registry. Runs on
    /// nmosSyncThread_ only.
    void syncNMOSResources();
    void requestNMOSSync();

    /// Applies one IS-05 patch to a receive stream. Runs on the
    /// Connection API's own thread, never on an audio one.
    /// How many receivers this node advertises that are taking nothing.
    /// They are what lets a controller subscribe this machine to a stream it
    /// does not have, rather than only move a subscription it already has.
    static constexpr size_t kSpareReceiverCount = 4;

    /// The label and, through nmosIdFor(), the id of one of those.
    static std::string spareReceiverName(size_t index);

    /// Where a transmit stream sends. The only end a controller can
    /// configure when the other one cannot answer for itself -- Dolby Atmos
    /// Connect has no control protocol, and its address and ports are fixed
    /// by its manual.
    bool applySenderConnectionPatch(const std::string& senderId,
                                    const ConnectionPatch& patch);

    /// A sender a controller switched off, kept so it can be switched on
    /// again: removing the stream takes it out of getTransmitSessions(), and
    /// a sender the API can no longer see is a crosspoint that goes off once
    /// and never back on.
    struct StoppedSender {
        SDPSession sdp;
        ChannelMapping mapping;
        uint16_t sourcePort{0};
    };
    mutable std::mutex stoppedSendersMutex_;
    std::map<std::string, StoppedSender> stoppedSenders_;

    /// The Connection API dropped the sender with this id. A sender this
    /// driver stopped loses its record and its reserved channels; any other
    /// sender is left alone.
    void releaseStoppedSender(const std::string& senderId);

    bool subscribeSpareReceiver(const std::string& receiverId,
                                const ConnectionPatch& patch);

    bool applyConnectionPatch(const std::string& receiverId, const ConnectionPatch& patch);

    /// What the Connection API serves, built from the same streams and the
    /// same derived ids the registry was given: a controller that reads
    /// one and patches the other has to be talking about the same things.
    std::vector<ConnectionSender> connectionSenders();
    std::vector<ConnectionReceiver> connectionReceivers();

    /// Which sender each receiver was patched onto, keyed by the receiver
    /// id IS-05 uses. A receive stream knows the address it listens to and
    /// nothing about whose id that address belonged to, so the answer to
    /// `active`'s sender_id exists nowhere else -- and a controller that
    /// reads null there can never show the receiver connected, nor offer
    /// the disconnect that hangs off being connected.
    ///
    /// Its own mutex rather than nmosSyncMutex_: that one guards the sync
    /// thread's wakeup and nothing here waits on a condition. The
    /// Connection API serves one client at a time, so today the writer in
    /// applyConnectionPatch and the reader in connectionReceivers() are
    /// the same thread; the mutex is what keeps that from being an
    /// assumption the next caller has to know about.
    std::map<std::string, std::string> receiverSenderIds_;
    std::mutex receiverSenderIdsMutex_;

    /// The streams as IS-04 describes them, for the registry and the Node
    /// API alike.
    std::vector<NMOSSenderResource> nmosSenderResources();
    std::vector<NMOSReceiverResource> nmosReceiverResources();

    /// The NMOS id for a stream of this name, or empty when NMOS is off.
    std::string nmosIdFor(const std::string& prefix, const std::string& name) const;

    /// The node id in use, empty when NMOS is off.


    // Whether Initialize() has run. See its comment: a second call used to add

    // a second pair of streams.

    std::atomic<bool> initialised_{false};


    // The context this device was constructed with. aspl::Object hands out a
    // const one and aspl::Storage wants a mutable one, so it is kept here
    // rather than const_cast away what the base class deliberately hid.
    std::shared_ptr<aspl::Context> context_;

    // Apple's persistent storage for a plug-in: AudioServerPlugInHostInterface's
    // storage operations, through libASPL. The sandbox a plug-in runs in may
    // write nowhere but the system's cache and temporary directories, and this
    // is what the host offers instead. Built in Initialize(), when the host
    // interface exists.
    std::shared_ptr<aspl::Storage> storage_;

    std::string nmosNodeId_;
    std::unique_ptr<PTPPeerObserver> ptpPeerObserver_;
    std::unique_ptr<RTCPMonitor> rtcpMonitor_;

    // Channels the mapper may hand out to streams, per direction. Set once
    // in the constructor from the persisted DeviceChannelSettings.rx/.tx and
    // never changed afterwards — selecting a different count only takes
    // effect the next time Core Audio starts this driver, which is why
    // ManagerApp disables the relevant selector while the driver is
    // installed (and disables the whole direction's selector when the
    // active compatibility profile rules that direction out).
    UInt32 usableRxChannelCount_{static_cast<UInt32>(kNumChannels)};
    UInt32 usableTxChannelCount_{static_cast<UInt32>(kNumChannels)};

    // Current configuration
    std::atomic<Float64> currentSampleRate_{48000.0};
    std::atomic<UInt32> currentBufferSize_{64};

    // State
    std::atomic<bool> ioRunning_{false};

    // Statistics
    std::atomic<uint64_t> inputUnderruns_{0};
    std::atomic<uint64_t> outputUnderruns_{0};
};

} // namespace AES67
