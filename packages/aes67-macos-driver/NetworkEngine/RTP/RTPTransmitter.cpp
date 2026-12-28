//
// RTPTransmitter.cpp
// AES67 macOS Driver - Build #9
// RTP packet transmitter with L16/L24 encoding and channel mapping
//

#include "RTPTransmitter.h"
#include "SimpleRTP.h"
#include "PCMCodec.h"
#include "NetworkEngine/PTP/PTPTime.h"
#include "NetworkEngine/RTP/DiscardTogether.h"
#include "NetworkEngine/RTP/MediaClock.h"
#include "NetworkEngine/RTP/PacketBudget.h"
#include "Driver/DebugLog.h"
#include <cstring>
#include <random>
#include <chrono>
#include <cerrno>
#include <utility>

namespace AES67 {

RTPTransmitter::RTPTransmitter(
    const SDPSession& sdp,
    const ChannelMapping& mapping,
    DeviceChannelBuffers& deviceChannels,
    const std::string& networkInterface,
    uint16_t sourcePort,
    int dscp,
    ReferenceClock referenceClock
)
    : sdp_(sdp)
    , mapping_(mapping)
    , deviceChannels_(deviceChannels)
    , networkInterface_(networkInterface)
    , sourcePort_(sourcePort)
    , dscp_(dscp)
    , referenceClock_(std::move(referenceClock))
{
    // See RTPReceiver: Statistics holds atomics, so memset over it is undefined
    // behaviour. reset() stores zero into each counter.
    stats_.reset();

    // Generate random SSRC
    std::random_device rd;
    ssrc_ = rd();

    // Pre-allocate buffers to avoid allocations in transmitLoop()
    // Audio buffer: max 512 frames × stream channels
    const size_t maxFrames = 512;
    const size_t maxAudioSamples = maxFrames * sdp_.numChannels;
    audioBuffer_.resize(maxAudioSamples);

    // Payload buffer: RTP header (12 bytes) + max audio payload
    // L24 is largest: 3 bytes/sample × channels × frames
    // size_t throughout: 3 * channels * frames is a buffer size, and an int
    // product overflows long before size_t would.
    const size_t maxPayloadSize =
        size_t{3} * static_cast<size_t>(sdp_.numChannels) * static_cast<size_t>(maxFrames);
    payloadBuffer_.resize(12 + maxPayloadSize);

    // Packet interval and payload size must agree, or the stream drifts:
    // send N samples every T, and the receiver's clock recovery expects
    // N/sampleRate == T. This used to hardcode T = 1 ms while taking N
    // from sdp_.framecount, so any stream whose framecount didn't happen
    // to be sampleRate/1000 — a 96 kHz stream with the default 48, say —
    // transmitted at the wrong rate.
    //
    // framecount is authoritative when present (it's an exact integer
    // sample count); ptime derives it otherwise. Either way both numbers
    // come from the same place.
    samplesPerPacket_ =
        PacketBudget::framesPerPacket(sdp_.sampleRate, sdp_.ptimeUs, sdp_.framecount);
    if (samplesPerPacket_ == 0) samplesPerPacket_ = 1; // never a zero-length packet
    // Clamp to the buffers sized above: framecount/ptime arrive from the
    // SDP or streams.json unvalidated, and transmitLoop() encodes
    // samplesPerPacket_ frames into audioBuffer_/payloadBuffer_
    // unconditionally -- past maxFrames that is a heap overflow (2026-08-31
    // audit; the receive side already rejects frameCount > 512 in
    // decodeL16/decodeL24, this is the transmit twin of that guard).
    // Ordinary profiles can exceed it too: 20 ms at 48 kHz is 960 frames.
    if (samplesPerPacket_ > maxFrames) {
        AES67_LOGF("RTPTransmitter: samplesPerPacket %u exceeds buffer ceiling %zu"
                   " - clamping (stream=%s; check ptime/framecount)",
                   samplesPerPacket_, maxFrames, sdp_.sessionName.c_str());
        samplesPerPacket_ = static_cast<uint32_t>(maxFrames);
    }

    const uint64_t intervalUs =
        (static_cast<uint64_t>(samplesPerPacket_) * 1000000ULL) / std::max<uint32_t>(sdp_.sampleRate, 1);
    packetInterval_ = std::chrono::microseconds(std::max<uint64_t>(intervalUs, 1));

    timestamp_ = RTP::SenderTimestamp(sdp_.sampleRate, samplesPerPacket_,
                                      MediaClock::directOffset(sdp_.mediaClockType));
}

RTPTransmitter::~RTPTransmitter() {
    stop();
}

bool RTPTransmitter::start() {
    if (running_ || rtpSocket_.isOpen()) {
        AES67_LOGF("RTPTransmitter::start: already running or socket open (stream=%s)",
                   sdp_.sessionName.c_str());
        return false; // Already running
    }

    // Validate SDP configuration
    if (sdp_.connectionAddress.empty() || sdp_.port == 0) {
        AES67_LOGF("RTPTransmitter::start: invalid SDP - address='%s' port=%u (stream=%s)",
                   sdp_.connectionAddress.c_str(), sdp_.port, sdp_.sessionName.c_str());
        return false;
    }

    if (sdp_.numChannels == 0 || sdp_.numChannels > 128) {
        AES67_LOGF("RTPTransmitter::start: invalid channel count %u (stream=%s)",
                   sdp_.numChannels, sdp_.sessionName.c_str());
        return false;
    }

    // Open RTP transmitter socket
    const char* ifaceIP = networkInterface_.empty() ? nullptr : networkInterface_.c_str();
    if (!rtpSocket_.openTransmitter(sdp_.connectionAddress.c_str(), sdp_.port, ifaceIP, sourcePort_, dscp_)) {
        AES67_LOGF("RTPTransmitter::start: socket open failed for %s:%u iface=%s (stream=%s)",
                   sdp_.connectionAddress.c_str(), sdp_.port,
                   networkInterface_.empty() ? "ANY" : networkInterface_.c_str(),
                   sdp_.sessionName.c_str());
        return false;
    }

    sequenceNumber_ = 0;
    discardOldAudio();

    // Record start time for precise packet timing, and next to it what the
    // media clock shows. a=mediaclk:direct ties the RTP timestamp to the
    // reference clock (RFC 7273 sec 5.2), so the first packet carries the
    // clock's own sample count; from there each packet adds its samples, and
    // transmitLoop() takes it from the clock again when that is called for.
    const std::optional<uint64_t> referenceNs =
        referenceClock_ ? referenceClock_() : std::nullopt;
    startTime_ = std::chrono::steady_clock::now();
    timestamp_.start(referenceNs, ptpSystemTimeNs());
    timestampChanges_.store(0, std::memory_order_relaxed);
    if (referenceClock_ && !referenceNs) {
        AES67_LOGF("RTPTransmitter::start: the reference clock is not locked; RTP timestamps "
                   "follow the system clock until it is (stream=%s)", sdp_.sessionName.c_str());
    }

    // Start transmit thread (elevated priority to prevent audio dropouts)
    running_ = true;
    transmitThread_ = std::thread([this]() {
        // Real cycle length is the stream's own packet time, not a guess.
        if (!AudioThreadPriority::configureForRealTime(sdp_.ptimeUs / 1000.0)) {
            AES67_LOGF("RTPTransmitter: failed to set RT priority on transmit thread (stream=%s)",
                       sdp_.sessionName.c_str());
        }
        transmitLoop();
    });

    return true;
}

void RTPTransmitter::stop() {
    if (!running_) {
        return;
    }

    running_ = false;

    if (transmitThread_.joinable()) {
        transmitThread_.join();
    }

    // Said here because the log writes a file, and the thread that took the
    // timestamps may not.
    if (const uint32_t changes = timestampChanges_.load(std::memory_order_relaxed)) {
        AES67_LOGF("RTPTransmitter: RTP timestamp taken from the reference clock again %u times "
                   "while sending, the last by %lld samples (stream=%s)",
                   changes, static_cast<long long>(timestamp_.correction()),
                   sdp_.sessionName.c_str());
    }

    rtpSocket_.close();
}

StatisticsSnapshot RTPTransmitter::getStatistics() const {
    // Return a consistent snapshot of atomic statistics
    return stats_.snapshot();
}

void RTPTransmitter::resetStatistics() {
    // Statistics::reset() is these counters' own answer, rather than ten of
    // its eleven stores written out here again. A transmitter keeps no
    // last-packet time of its own: the eleventh store clears a field nothing
    // in this repository writes.
    stats_.reset();
}

bool RTPTransmitter::updateMapping(const ChannelMapping& newMapping) {
    // Every channel this would read from has to be one the device has, whether
    // the mapping routes them itself or takes the block it was given -- the
    // same check RTPReceiver::updateMapping makes, and now literally so.
    if (!mappingFitsDevice(newMapping, sdp_.numChannels)) {
        return false;
    }

    // Stop, update, restart
    const bool wasRunning = running_;
    if (wasRunning) {
        stop();
    }

    mapping_ = newMapping;

    if (wasRunning) {
        return start();
    }

    return true;
}

void RTPTransmitter::transmitLoop() {
    // Derived in the constructor, consistent with packetInterval_.
    const size_t samplesPerPacket = samplesPerPacket_;

    // The interval as a fraction, not rounded to whole microseconds: the
    // frames in one packet last framesPerPacket/sampleRate seconds, which at
    // 48 kHz divides exactly and at 44.1 kHz does not. packetInterval_ keeps
    // the rounded value for everything that only needs an order of magnitude;
    // the loop below paces on the exact one, carrying the remainder, so the
    // rate this sends at is the rate it carries. Rounded, 44.1 kHz went out
    // 0.07% fast and drained the ring buffer the device fills.
    const PacketBudget::PacketInterval exact =
        PacketBudget::packetInterval(static_cast<uint32_t>(samplesPerPacket), sdp_.sampleRate);
    uint32_t remainderCarry = 0;

    auto nextTransmitTime = startTime_;
    bool unsupportedEncodingLogged = false;

    while (running_) {
        // Wait until next transmit time (precise 1ms intervals)
        std::this_thread::sleep_until(nextTransmitTime);
        if (referenceClock_ && timestamp_.checkDue()) followReferenceClock(nextTransmitTime);
        uint64_t stepNs = exact.wholeNs;
        remainderCarry += exact.remainder;
        if (sdp_.sampleRate > 0 && remainderCarry >= sdp_.sampleRate) {
            stepNs += remainderCarry / sdp_.sampleRate;
            remainderCarry %= sdp_.sampleRate;
        }
        nextTransmitTime += std::chrono::nanoseconds(stepNs);

        // Read audio from device channels (silence-fills on underrun)
        // Always send packets even with empty ring buffers — AES67 requires
        // continuous packet flow for receiver clock recovery
        readDeviceChannels(audioBuffer_.data(), samplesPerPacket);

        // Encode payload based on encoding type
        uint8_t* payload = payloadBuffer_.data();
        size_t payloadSize = 0;

        if (sdp_.encoding == "L16") {
            encodeL16(audioBuffer_.data(), samplesPerPacket, payload);
            payloadSize = samplesPerPacket * sdp_.numChannels * 2; // 2 bytes/sample
        } else if (sdp_.encoding == "L24") {
            encodeL24(audioBuffer_.data(), samplesPerPacket, payload);
            payloadSize = samplesPerPacket * sdp_.numChannels * 3; // 3 bytes/sample
        } else {
            if (!unsupportedEncodingLogged) {
                AES67_LOGF("RTPTransmitter::transmitLoop: unsupported encoding '%s' - no packets will be sent (stream=%s)",
                           sdp_.encoding.c_str(), sdp_.sessionName.c_str());
                unsupportedEncodingLogged = true;
            }
            continue; // Unsupported encoding
        }

        // Send RTP packet
        sendPacket(payload, payloadSize, timestamp_.current());

        // Update timestamp (increment by samples per packet)
        timestamp_.advance();
    }
}

void RTPTransmitter::followReferenceClock(std::chrono::steady_clock::time_point due) {
    std::optional<uint64_t> referenceNs = referenceClock_();
    if (referenceNs) {
        // What the clock showed when this packet was due, not when this thread
        // got to run: a late wake-up is not a step.
        const auto late = std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - due).count();
        const uint64_t lateNs = late > 0 ? static_cast<uint64_t>(late) : 0;
        referenceNs = *referenceNs > lateNs ? *referenceNs - lateNs : 0;
    }
    if (timestamp_.check(referenceNs) != RTP::SenderTimestamp::Change::None) {
        timestampChanges_.fetch_add(1, std::memory_order_relaxed);
    }
}

void RTPTransmitter::discardOldAudio() {
    std::vector<size_t> channels;
    const auto read = [&](size_t deviceChannel) {
        if (deviceChannel < deviceChannels_.size()) channels.push_back(deviceChannel);
    };
    if (mapping_.routes.empty()) {
        for (size_t channel = 0; channel < sdp_.numChannels; ++channel) {
            read(mapping_.deviceChannelStart + channel);
        }
    }
    for (const ChannelRoute& route : mapping_.routes) read(route.deviceChannel);

    // Core Audio writes all channels of a block in much less than this.
    const auto pause = [] { std::this_thread::sleep_for(std::chrono::milliseconds(1)); };
    if (!RTP::discardTogether(deviceChannels_, channels, pause)) {
        AES67_LOGF("RTPTransmitter: the channels could not be started in step (stream=%s)",
                   sdp_.sessionName.c_str());
    }
}

bool RTPTransmitter::readDeviceChannels(float* interleavedAudio, size_t frameCount) {
    // Validate mapping. Only meaningful for the sequential case: a routed
    // mapping names its device channels one by one and each is checked below,
    // exactly as RTPReceiver does.
    if (mapping_.routes.empty()) {
        const size_t deviceChannelEnd = mapping_.deviceChannelStart + sdp_.numChannels;
        if (deviceChannelEnd > 128) {
            return false;
        }
    }

    // Stack-allocated temporary buffer for reading each channel
    constexpr size_t kMaxFrames = 512;
    if (frameCount > kMaxFrames) {
        return false;
    }

    float channelBuffer[kMaxFrames];
    bool hadUnderrun = false;

    // The mirror of RTPReceiver::mapChannelsToDevice. This used to read the
    // sequential block unconditionally and ignore ChannelMapping::routes
    // altogether, while StreamChannelMapper recorded ownership against the
    // routes and RTPReceiver honoured them: a stream persisted with
    // deviceChannelStart=64 and routes onto 0-7 had its channels marked as
    // owned at 0-7 and was transmitted from 64-71 -- a block it does not own
    // and another stream may be driving. Wrong audio on the wire, no error.
    const auto readFrom = [&](size_t deviceChannel) {
        if (deviceChannel >= 128) {
            std::memset(channelBuffer, 0, frameCount * sizeof(float));
            return;
        }
        const size_t samplesRead = deviceChannels_[deviceChannel].read(channelBuffer, frameCount);
        if (samplesRead < frameCount) {
            // Ring buffer underrun - fill remainder with silence
            std::memset(&channelBuffer[samplesRead], 0,
                       (frameCount - samplesRead) * sizeof(float));
            hadUnderrun = true;
        }
    };

    // Read each device channel and interleave into output
    // Result: [ch0_f0, ch1_f0, ch0_f1, ch1_f1, ...]
    for (size_t streamChannel = 0; streamChannel < sdp_.numChannels; ++streamChannel) {
        if (mapping_.routes.empty()) {
            readFrom(mapping_.deviceChannelStart + streamChannel);
            interleaveChannel(channelBuffer, interleavedAudio, frameCount,
                              sdp_.numChannels, streamChannel);
            continue;
        }

        // A stream channel with no route carries silence: there is no device
        // channel to take it from, and the slot still has to be filled or the
        // interleaved packet keeps whatever was in the buffer. The first route
        // wins if a controller gave a stream channel more than one source --
        // the other direction is a mix, which this driver does not do.
        bool routed = false;
        for (const ChannelRoute& route : mapping_.routes) {
            if (route.streamChannel != streamChannel) continue;
            readFrom(route.deviceChannel);
            routed = true;
            break;
        }
        if (!routed) {
            std::memset(channelBuffer, 0, frameCount * sizeof(float));
        }
        interleaveChannel(channelBuffer, interleavedAudio, frameCount,
                          sdp_.numChannels, streamChannel);
    }

    // Return false if we had underrun (indicates audio not ready)
    return !hadUnderrun;
}

void RTPTransmitter::encodeL16(const float* audio, size_t frameCount, uint8_t* payload) {
    // vDSP-accelerated on Apple, scalar fallback elsewhere — identical
    // bytes either way, pinned by TestPCMCodec. See PCMCodec.h.
    encodeL16BE(audio, frameCount * sdp_.numChannels, payload);
}

void RTPTransmitter::encodeL24(const float* audio, size_t frameCount, uint8_t* payload) {
    encodeL24BE(audio, frameCount * sdp_.numChannels, payload);
}

void RTPTransmitter::sendPacket(const uint8_t* payload, size_t payloadSize, uint32_t timestamp) {
    if (!rtpSocket_.isOpen() || !payload || payloadSize == 0) {
        return;
    }

    // Build RTP packet
    RTP::RTPPacket packet;
    packet.header.version = 2;
    packet.header.padding = 0;
    packet.header.extension = 0;
    packet.header.cc = 0;
    packet.header.marker = 0;
    packet.header.payloadType = sdp_.payloadType;
    packet.header.sequenceNumber = sequenceNumber_++;
    packet.header.timestamp = timestamp;
    packet.header.ssrc = ssrc_;
    packet.payload = const_cast<uint8_t*>(payload);
    packet.payloadSize = payloadSize;

    // Send packet
    ssize_t bytesSent = rtpSocket_.send(packet);

    if (bytesSent < 0) {
        // Send failed — count via malformedPackets (repurposed as send error counter for TX)
        uint64_t count = stats_.malformedPackets.fetch_add(1, std::memory_order_relaxed) + 1;
        // Log first occurrence and then every 100th to avoid flooding
        if (count == 1 || count % 100 == 0) {
            AES67_LOGF("RTPTransmitter::sendPacket: send failed #%llu (seq=%u, errno=%d: %s) stream=%s",
                       (unsigned long long)count, sequenceNumber_ - 1,
                       errno, strerror(errno), sdp_.sessionName.c_str());
        }
        return;
    }
    stats_.bytesSent.fetch_add(payloadSize, std::memory_order_relaxed);
}

} // namespace AES67
