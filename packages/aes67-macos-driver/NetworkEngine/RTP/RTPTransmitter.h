/// @file RTPTransmitter.h
/// @brief RTP packet transmitter with L16/L24 encoding and channel mapping.

#pragma once

#include "Shared/Types.h"
#include "Shared/RingBuffer.hpp"
#include "Driver/SDPParser.h"
#include "NetworkEngine/StreamChannelMapper.h"
#include "SimpleRTP.h"
#include "NetworkEngine/RTP/RingsInStep.h"
#include "NetworkEngine/RTP/SenderTimestamp.h"
#include "Driver/AudioThreadPriority.h"
#include <thread>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>

namespace AES67 {

/// Reads audio from device output ring buffers and transmits as RTP multicast packets.
///
/// Single transmit thread using sleep_until pacing for drift-free timing.
/// Sends continuous packets (including silence) for receiver clock recovery.
class RTPTransmitter {
public:
    using DeviceChannelBuffers = std::array<SPSCRingBuffer<float>, 128>;

    /// The time of the clock the session description names, in nanoseconds
    /// since its epoch, or nothing while it is not locked. Asked by start() on
    /// the caller's thread and then ten times a second on the transmit thread,
    /// so it must neither block nor allocate.
    using ReferenceClock = std::function<std::optional<uint64_t>()>;

    /// @param sdp SDP session describing the TX stream configuration.
    /// @param mapping Channel mapping from device channels to stream channels.
    /// @param deviceChannels Reference to device output ring buffers.
    /// @param networkInterface Interface name ("en0") or IP to bind multicast. Empty = default.
    /// @param sourcePort Explicit local UDP port to bind before sending, or
    ///   0 (default) for the kernel-assigned ephemeral one every profile
    ///   but DMA uses. See CompatibilityProfile::
    ///   useFixedMulticastWithPerFlowSourcePort and RTPSocket::openTransmitter.
    /// @param dscp DSCP codepoint to mark outgoing packets with, or -1
    ///   (default) to leave them unmarked. Comes from the active profile's
    ///   CompatibilityProfile::recommendedDscp.
    /// @param referenceClock What the RTP timestamp follows: the stream's PTP
    ///   clock. While it is not locked, and when this is empty (default), the
    ///   timestamp starts from the system clock. See SenderTimestamp for when
    ///   it is taken again.
    RTPTransmitter(
        const SDPSession& sdp,
        const ChannelMapping& mapping,
        DeviceChannelBuffers& deviceChannels,
        const std::string& networkInterface = "",
        uint16_t sourcePort = 0,
        int dscp = -1,
        ReferenceClock referenceClock = {}
    );

    ~RTPTransmitter();

    // Prevent copy/move
    RTPTransmitter(const RTPTransmitter&) = delete;
    RTPTransmitter& operator=(const RTPTransmitter&) = delete;

    //
    // Control
    //

    /// False when it cannot, with nothing of it left open or running.
    bool start();
    void stop();
    bool isRunning() const { return running_.load(); }

    //
    // Status
    //

    StatisticsSnapshot getStatistics() const;
    void resetStatistics();

    //
    // Configuration
    //

    /// From the next start() on; not while it runs. Whether every channel of it
    /// exists is for whoever gives it: see mappingFitsDevice().
    void setMapping(const ChannelMapping& mapping) { mapping_ = mapping; }
    const SDPSession& getSDPSession() const { return sdp_; }
    const ChannelMapping& getMapping() const { return mapping_; }

private:
    // Transmit thread function
    void transmitLoop();

    /// Holds the timestamp of the packet that was due at `due` to the
    /// reference clock. On the transmit thread, at a packet boundary.
    void followReferenceClock(std::chrono::steady_clock::time_point due);

    /// What start() does once it may; it can throw with the socket open.
    bool openAndRun();

    /// Works out which rings this stream reads and drops what they hold, before
    /// its thread exists. Core Audio goes on writing them while nobody reads,
    /// until they are full: sent from there, the audio would be late by all of
    /// that for ever.
    void prepareRings();

    /// Reads audio from the device channels and interleaves it: the same number
    /// of frames from each, so that none gets ahead of the others, and silence
    /// for the rest.
    void readDeviceChannels(float* interleavedAudio, size_t frameCount);

    // Audio encoding
    void encodeL16(const float* audio, size_t frameCount, uint8_t* payload);
    void encodeL24(const float* audio, size_t frameCount, uint8_t* payload);

    // Send RTP packet
    void sendPacket(const uint8_t* payload, size_t payloadSize, uint32_t timestamp);

    // Configuration
    SDPSession sdp_;
    ChannelMapping mapping_;
    DeviceChannelBuffers& deviceChannels_;
    std::string networkInterface_;
    uint16_t sourcePort_{0};
    int dscp_{-1};
    ReferenceClock referenceClock_;

    // RTP socket
    RTP::RTPSocket rtpSocket_;

    // Threading
    std::thread transmitThread_;
    std::atomic<bool> running_{false};

    // Statistics (atomic operations, no mutex needed for individual updates)
    Statistics stats_;

    // RTP state
    uint16_t sequenceNumber_{0};
    RTP::SenderTimestamp timestamp_{48000, 48, 0};  // the constructor's to replace
    std::atomic<uint32_t> timestampChanges_{0};     // times taken again since start()
    uint32_t ssrc_{0};

    // Timing
    std::chrono::steady_clock::time_point startTime_;
    std::chrono::microseconds packetInterval_;
    /// Samples per packet, derived alongside packetInterval_ so the two
    /// always agree — see the constructor.
    uint32_t samplesPerPacket_{48};

    // The device channel of each stream channel, nothing for silence, and what
    // keeps those channels in step. The transmit thread's alone while it runs.
    std::vector<std::optional<size_t>> sources_;
    RTP::RingsInStep rings_{{}, {}};

    // Audio buffer (reused to avoid allocations)
    std::vector<float> audioBuffer_;
    std::vector<uint8_t> payloadBuffer_;
};

} // namespace AES67
