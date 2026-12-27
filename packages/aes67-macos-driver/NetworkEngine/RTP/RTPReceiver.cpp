//
// RTPReceiver.cpp
// AES67 macOS Driver - Build #9
// RTP packet receiver with L16/L24 decoding and channel mapping integration
//

#include "RTPReceiver.h"
#include "SimpleRTP.h"
#include "PCMCodec.h"
#include "Driver/DebugLog.h"
#include "NetworkEngine/SelectWait.h"
#include "NetworkEngine/RTP/PacketBudget.h"
#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <chrono>
#include <sys/select.h>

namespace AES67 {

RTPReceiver::RTPReceiver(
    const SDPSession& sdp,
    const ChannelMapping& mapping,
    DeviceChannelBuffers& deviceChannels,
    size_t jitterBufferDepth,
    const std::string& networkInterface,
    uint32_t playoutDelaySamples
)
    : sdp_(sdp)
    , mapping_(mapping)
    , deviceChannels_(deviceChannels)
    , jitterBuffer_(jitterBufferDepth > 0 ? jitterBufferDepth
                                          : LockFreeCircularJitterBuffer::DEFAULT_BUFFER_SIZE)
    , networkInterface_(networkInterface)
{
    // Samples per packet, derived the SAME way RTPTransmitter does — this
    // must match, or the receiver consumes at a different cadence than the
    // sender produces and starves or overruns. Explicit a=framecount wins
    // when present; otherwise derive from ptimeUs (a bare sub-millisecond
    // a=ptime with no framecount — ST 2110-30 Level B's 125 us — landed on
    // the wrong value while framecount defaulted to 48 and was treated as
    // "present"). Never zero.
    const uint32_t rate = std::max<uint32_t>(sdp_.sampleRate, 1);
    const uint32_t samplesPerPacket = std::max<uint32_t>(
        PacketBudget::framesPerPacket(rate, sdp_.ptimeUs, sdp_.framecount), 1);
    samplesPerPacket_ = samplesPerPacket;

    // Playout delay, expressed the way installers think about it (samples)
    // and applied the way this receiver can honour it (packets of cushion
    // before paced consumption begins).
    if (playoutDelaySamples > 0) {
        const size_t packets = (playoutDelaySamples + samplesPerPacket - 1) / samplesPerPacket;
        prefillPacketCount_ = std::max<size_t>(packets, 1); // a zero cushion starves immediately

        // The cushion is counted in packets of jitter buffer, so it cannot be
        // deeper than the buffer has slots: the pre-fill gate below waits for
        // getBufferedPacketCount() to reach this number, and a number the
        // buffer can never hold is a gate that never opens -- permanent
        // silence, with nothing logged. Two independently valid settings got
        // there: 4800 samples of playout delay on a 125 us stream needs 800
        // packets, against a 256-slot default buffer.
        const size_t capacity = jitterBuffer_.getMaxBufferSize();
        if (prefillPacketCount_ > capacity) {
            AES67_LOGF("RTPReceiver: playout delay of %u samples needs %zu packets of cushion "
                       "but the jitter buffer holds %zu; using %zu\n",
                       playoutDelaySamples, prefillPacketCount_, capacity, capacity);
            prefillPacketCount_ = capacity;
        }
    }

    // stats_.reset(), not memset: Statistics is eleven std::atomic members, so
    // writing over it with memset is undefined behaviour -- and the counters are
    // read from another thread while the receiver runs, which is exactly where
    // that bites. reset() stores zero into each one.
    stats_.reset();

    // Pre-allocate audio buffer to avoid allocations in receiveLoop()
    // Max kMaxFramesPerPacket frames × stream channels (512 × 64 = 32768 floats
    // for the widest flow)
    const size_t maxFrames = kMaxFramesPerPacket;
    const size_t maxSamples = maxFrames * sdp_.numChannels;
    audioBuffer_.resize(maxSamples);

    // Interval derived FROM samplesPerPacket so the two always agree, same
    // as the transmitter — consume one packet's worth of samples per
    // interval. In nanoseconds: 16 samples at 48 kHz last 333.3 us, and a
    // consumer that waits 333 runs 0.1% fast, through its whole cushion in a
    // couple of seconds.
    packetInterval_ = std::chrono::nanoseconds(std::max<uint64_t>(
        PacketBudget::packetInterval(samplesPerPacket, rate).wholeNs, 1));

    readSourceFilters();

    // Resolve network interface name to IP address
    if (!networkInterface_.empty()) {
        const bool looksLikeIP = std::all_of(networkInterface_.begin(), networkInterface_.end(),
                                             [](char c) { return c == '.' || isdigit(c); });

        if (looksLikeIP) {
            resolvedInterfaceIP_ = networkInterface_;
            AES67_LOGF("RTPReceiver: using interface IP %s directly (stream=%s)",
                       resolvedInterfaceIP_.c_str(), sdp_.sessionName.c_str());
        } else {
            resolvedInterfaceIP_ = NetworkInterfaceDetection::getInterfaceIPAddress(networkInterface_);
            if (resolvedInterfaceIP_.empty()) {
                AES67_LOGF("RTPReceiver: WARNING - failed to resolve interface '%s' to IP, "
                           "falling back to INADDR_ANY (stream=%s)",
                           networkInterface_.c_str(), sdp_.sessionName.c_str());
            } else {
                AES67_LOGF("RTPReceiver: resolved interface '%s' to IP %s (stream=%s)",
                           networkInterface_.c_str(), resolvedInterfaceIP_.c_str(),
                           sdp_.sessionName.c_str());
            }
        }
    }
}

RTPReceiver::~RTPReceiver() {
    stop();
}

bool RTPReceiver::start() {
    if (running_ || rtpSocket_.isOpen()) {
        AES67_LOGF("RTPReceiver::start: already running or socket open (stream=%s)",
                   sdp_.sessionName.c_str());
        return false; // Already running
    }

    // Validate SDP configuration
    if (sdp_.connectionAddress.empty() || sdp_.port == 0) {
        AES67_LOGF("RTPReceiver::start: invalid SDP - address='%s' port=%u (stream=%s)",
                   sdp_.connectionAddress.c_str(), sdp_.port, sdp_.sessionName.c_str());
        return false;
    }

    if (sdp_.numChannels == 0 || sdp_.numChannels > 128) {
        AES67_LOGF("RTPReceiver::start: invalid channel count %u (stream=%s)",
                   sdp_.numChannels, sdp_.sessionName.c_str());
        return false;
    }

    // Open RTP receiver socket, optionally bound to a specific interface
    const char* ifaceIP = resolvedInterfaceIP_.empty() ? nullptr : resolvedInterfaceIP_.c_str();
    if (!rtpSocket_.openReceiver(sdp_.connectionAddress.c_str(), sdp_.port, ifaceIP)) {
        AES67_LOGF("RTPReceiver::start: socket open failed for %s:%u iface=%s (stream=%s)",
                   sdp_.connectionAddress.c_str(), sdp_.port,
                   resolvedInterfaceIP_.empty() ? "ANY" : resolvedInterfaceIP_.c_str(),
                   sdp_.sessionName.c_str());
        return false;
    }

    AES67_LOGF("RTPReceiver::start: opened socket for %s:%u on interface %s (stream=%s)",
               sdp_.connectionAddress.c_str(), sdp_.port,
               resolvedInterfaceIP_.empty() ? "INADDR_ANY" : resolvedInterfaceIP_.c_str(),
               sdp_.sessionName.c_str());

    // Reset the jitter buffer and the time line. Neither thread runs yet, and
    // starting them publishes all of this to both.
    jitterBuffer_.reset();
    sequence_ = RTP::SequenceTracker(static_cast<uint32_t>(prefillPacketCount_));
    runStart_.store(0, std::memory_order_relaxed);
    newestPosition_.store(0, std::memory_order_relaxed);
    playingPosition_.store(1, std::memory_order_relaxed);

    // Start receive thread (producer - adds packets to jitter buffer)
    running_ = true;
    receiveThread_ = std::thread([this]() {
        // Real cycle length is the stream's own packet time, not a guess.
        if (!AudioThreadPriority::configureForRealTime(sdp_.ptimeUs / 1000.0)) {
            AES67_LOGF("RTPReceiver: failed to set RT priority on receive thread (stream=%s)",
                       sdp_.sessionName.c_str());
        }
        receiveLoop();
    });

    // Start consume thread (consumer - reads from jitter buffer and writes to ring buffers)
    consumeThread_ = std::thread([this]() {
        if (!AudioThreadPriority::configureForRealTime(sdp_.ptimeUs / 1000.0)) {
            AES67_LOGF("RTPReceiver: failed to set RT priority on consume thread (stream=%s)",
                       sdp_.sessionName.c_str());
        }
        consumeLoop();
    });

    return true;
}

void RTPReceiver::stop() {
    if (!running_) {
        return;
    }

    running_ = false;

    if (receiveThread_.joinable()) {
        receiveThread_.join();
    }

    if (consumeThread_.joinable()) {
        consumeThread_.join();
    }

    rtpSocket_.close();
    connected_ = false;
}

StatisticsSnapshot RTPReceiver::getStatistics() const {
    // Return a consistent snapshot of atomic statistics
    return stats_.snapshot();
}

void RTPReceiver::resetStatistics() {
    // Statistics::reset() is these counters' own answer, rather than ten of
    // its eleven stores written out here again.
    stats_.reset();

    // lastPacketTimeNs_ is this class's own, and it is the one isConnected()
    // and getTimeSinceLastPacket() read -- Statistics::lastPacketTimeNs is
    // written by nothing in this repository. It was left behind by every
    // reset until now, so a reset receiver went on reporting itself connected
    // and measuring from a packet no counter admitted to any more.
    lastPacketTimeNs_.store(0, std::memory_order_release);

    // The jitter buffer and the two threads' positions in it are not
    // statistics. Zeroing them here, under a receiver that was running, left
    // the consumer asking for packets the sender was long past.
}

bool RTPReceiver::isConnected() const {
    if (!connected_) {
        return false;
    }

    // Consider disconnected if no packet in last 1 second
    int64_t lastNs = lastPacketTimeNs_.load(std::memory_order_acquire);
    if (lastNs == 0) return false;
    auto now = std::chrono::steady_clock::now();
    int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count();

    return (nowNs - lastNs) < 1000000000LL; // 1 second in ns
}

int64_t RTPReceiver::getTimeSinceLastPacket() const {
    if (!connected_) {
        return -1;
    }

    int64_t lastNs = lastPacketTimeNs_.load(std::memory_order_acquire);
    if (lastNs == 0) return -1;
    auto now = std::chrono::steady_clock::now();
    int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count();

    return (nowNs - lastNs) / 1000000; // ns to ms
}

bool RTPReceiver::updateMapping(const ChannelMapping& newMapping) {
    // Every channel this would write to has to be one the device has, whether
    // the mapping routes them itself or takes the block it was given.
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

void RTPReceiver::receiveLoop() {
    fd_set readfds;
    RTP::RTPPacket packet;

    // Re-join the multicast group every few seconds so reception recovers on
    // its own after a network-interface flap (cable unplug/replug), which can
    // silently drop the membership while leaving the socket open. This is not
    // the real-time audio callback — it runs on the receive thread — so a
    // periodic setsockopt here is safe.
    auto lastRejoin = std::chrono::steady_clock::now();

    while (running_) {
        const auto now = std::chrono::steady_clock::now();
        if (now - lastRejoin >= std::chrono::seconds(5)) {
            rtpSocket_.rejoinMulticast();
            lastRejoin = now;
        }

        // Set up select with 1ms timeout (responsive but not spinning)
        FD_ZERO(&readfds);
        int sockfd = rtpSocket_.getFd();
        if (sockfd < 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        int maxFd = -1;
        if (!addReadable(sockfd, &readfds, maxFd)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        // 1 ms: responsive without spinning.
        const SelectOutcome outcome = waitReadable(maxFd, &readfds, 1);
        if (outcome == SelectOutcome::Failed) {
            // A descriptor that select() rejects will reject every following
            // call too, and continuing on it burned a core doing nothing
            // (2026-09-04 audit). Stop the loop; the socket comes back with a
            // restart, not by asking again.
            AES67_LOGF("RTPReceiver: select() failed on the RTP socket (errno=%d) — "
                       "receive loop stopping (stream=%s)",
                       errno, sdp_.sessionName.c_str());
            break;
        }
        if (outcome == SelectOutcome::Ready && FD_ISSET(sockfd, &readfds)) {
            struct in_addr source{};
            ssize_t bytesReceived = rtpSocket_.receive(packet, receiveBuffer_,
                                                       sizeof(receiveBuffer_), &source);
            if (bytesReceived > 0 && takesSource(source.s_addr)) {
                processPacket(packet);
            }
        }
    }
}

void RTPReceiver::consumeLoop() {
    // This thread pulls packets from the jitter buffer in order and writes
    // decoded audio to the device ring buffers, one packet per packetInterval_
    // using sleep_until (mirrors RTPTransmitter::transmitLoop pattern).
    //
    // It walks the positions SequenceTracker hands out, which are contiguous
    // whatever the sender does. Three words pass between the two threads, and
    // each has one writer:
    //
    //   runStart_         receive thread: where the latest run of packets
    //                     begins -- the first packet, a restarted sender, or
    //                     the far side of a gap too long to fill
    //   newestPosition_   receive thread: the newest packet. Stored with
    //                     release after that packet is in the buffer and after
    //                     runStart_, so reading it with acquire is enough to
    //                     see both
    //   playingPosition_  this thread: what is wanted next. The receive thread
    //                     reads it to tell a late packet from a useful one. It
    //                     only grows, so a stale value errs on the safe side
    //
    // A new run starts at the position after the old one's last. Nothing has
    // to be flushed and nobody waits for anybody: this thread plays out what
    // it still holds of the old run, arrives at the new one, and lets the
    // cushion build up again there.

    size_t outputLength = 0;
    uint64_t presentationTime = 0;

    uint64_t next = playingPosition_.load(std::memory_order_relaxed);
    uint64_t runSeen = 0;
    const uint64_t cushion = prefillPacketCount_;
    const uint64_t capacity = jitterBuffer_.getMaxBufferSize();

    // Pre-fill: wait for enough packets to have a cushion against network
    // jitter, at the start and at every new run. During this time Core Audio
    // reads empty ring buffers and fills silence (existing AES67IOHandler
    // behavior).
    bool prefilling = true;

    // Target absolute wall-clock times so we don't accumulate drift from
    // variable decode/write latency. This is the same pattern used by
    // RTPTransmitter::transmitLoop().
    auto nextConsumeTime = std::chrono::steady_clock::now();

    // Adaptive rate matching state
    double rateAdjustment = 0.0;        // current fractional adjustment
    size_t packetsSinceRateCheck = 0;

    while (running_) {
        std::this_thread::sleep_until(nextConsumeTime);

        // Advance target time (with rate adjustment applied)
        auto adjustedInterval = std::chrono::nanoseconds(
            static_cast<int64_t>(packetInterval_.count() * (1.0 + rateAdjustment))
        );
        nextConsumeTime += adjustedInterval;

        const uint64_t newest = newestPosition_.load(std::memory_order_acquire);
        uint64_t waiting = newest >= next ? newest - next + 1 : 0;

        // More behind than the buffer has slots: the newest packets are being
        // turned away for want of one, and playing on would only bring this
        // thread to the holes they left. Step up to the usual cushion.
        if (waiting > capacity) {
            next = newest - cushion + 1;
            waiting = cushion;
            playingPosition_.store(next, std::memory_order_release);
            stats_.overruns.fetch_add(1, std::memory_order_relaxed);
        }

        const uint64_t runStart = runStart_.load(std::memory_order_relaxed);
        if (runStart != runSeen && next >= runStart) {
            runSeen = runStart;
            prefilling = true;
        }
        if (prefilling) {
            if (waiting < cushion) continue;
            prefilling = false;
        }

        if (waiting == 0) {
            // Buffer completely empty — underrun. Write nothing and stay
            // where we are: the packet may still arrive, and then it is
            // played. If it turns out to be lost, the packet after it says so
            // and its place is filled below, once.
            stats_.underruns.fetch_add(1, std::memory_order_relaxed);
        } else {
            const bool gotPacket = jitterBuffer_.getNextPacket(
                jitterReadBuffer_,
                sizeof(jitterReadBuffer_),
                outputLength,
                presentationTime,
                next
            );

            // This position is settled now, one way or the other: a packet
            // for it that is still on its way is too late.
            ++next;
            playingPosition_.store(next, std::memory_order_release);

            if (!gotPacket) {
                // A later packet is here and this one is not: it was lost
                // (counted where the gap was seen, in updateStats). Silence
                // takes its place, or everything after it would come early.
                writeSilence();
            } else if (sdp_.encoding == "L16") {
                decodeL16(jitterReadBuffer_, outputLength);
            } else if (sdp_.encoding == "L24") {
                decodeL24(jitterReadBuffer_, outputLength);
            }
        }

        // ── Adaptive rate matching ──────────────────────────────────
        // Every kRateCheckIntervalPackets, sample the first mapped channel's
        // ring buffer fill level and nudge the consume rate to keep it near 50%.
        ++packetsSinceRateCheck;
        if (packetsSinceRateCheck >= kRateCheckIntervalPackets) {
            packetsSinceRateCheck = 0;

            // The first channel this stream actually writes to, which is not
            // the block start once a controller has routed it elsewhere.
            size_t deviceCh = firstDeviceChannel();
            if (deviceCh < 128) {
                const auto& ringBuf = deviceChannels_[deviceCh];
                const size_t cap = ringBuf.capacity();
                if (cap > 0) {
                    double fillRatio = static_cast<double>(ringBuf.available()) /
                                       static_cast<double>(cap);
                    double error = fillRatio - kTargetFillRatio;

                    // Positive error (buffer too full) → speed up consumption (negative adjust)
                    // Negative error (buffer too empty) → slow down consumption (positive adjust)
                    rateAdjustment -= error * kRateAdjustmentGain;

                    // Clamp to maximum adjustment range
                    if (rateAdjustment > kMaxRateAdjustment) rateAdjustment = kMaxRateAdjustment;
                    if (rateAdjustment < -kMaxRateAdjustment) rateAdjustment = -kMaxRateAdjustment;
                }
            }
        }
    }
}

void RTPReceiver::processPacket(const RTP::RTPPacket& packet) {
    if (!validatePacket(packet)) {
        uint64_t count = stats_.malformedPackets.fetch_add(1, std::memory_order_relaxed) + 1;
        // Log first occurrence and then every 100th to avoid flooding
        if (count == 1 || count % 100 == 0) {
            AES67_LOGF("RTPReceiver: malformed packet #%llu (ver=%u pt=%u size=%zu, expected pt=%u) stream=%s",
                       (unsigned long long)count, packet.header.version,
                       packet.header.payloadType, packet.payloadSize,
                       sdp_.payloadType, sdp_.sessionName.c_str());
        }
        return;
    }

    // Get RTP header info
    uint16_t sequenceNumber = packet.header.sequenceNumber;
    uint32_t timestamp = packet.header.timestamp;

    // Get payload
    const uint8_t* payload = packet.payload;
    size_t payloadSize = packet.payloadSize;

    if (!payload || payloadSize == 0) {
        uint64_t count = stats_.malformedPackets.fetch_add(1, std::memory_order_relaxed) + 1;
        if (count == 1 || count % 100 == 0) {
            AES67_LOGF("RTPReceiver: empty payload in packet #%llu (seq=%u) stream=%s",
                       (unsigned long long)count, sequenceNumber, sdp_.sessionName.c_str());
        }
        return;
    }

    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();

    // Where this packet goes on the time line, if anywhere
    const uint64_t playing = playingPosition_.load(std::memory_order_acquire);
    const uint32_t ssrc = packet.header.ssrc;
    const RTP::SequenceTracker::Result place =
        sequence_.track(ssrc, sequenceNumber, nowNs, playing);

    if (place.verdict == RTP::SequenceTracker::Verdict::OtherSource) {
        // Two senders on one group and port (RFC 3550 sec 8.2). Interleaving
        // them is noise, so the one already playing is kept.
        if (otherSourcePackets_++ % 10000 == 0) {
            AES67_LOGF("RTPReceiver: ignoring a second sender, SSRC %08x (stream=%s)",
                       ssrc, sdp_.sessionName.c_str());
        }
        return;
    }

    // Update connection state
    connected_ = true;
    lastPacketTimeNs_.store(nowNs, std::memory_order_release);

    // Update statistics
    updateStats(place, payloadSize);

    if (!place.plays()) return;

    const bool newRun = place.verdict == RTP::SequenceTracker::Verdict::Restart;

    // Calculate presentation time from RTP timestamp delta (wraparound-safe)
    // RTP timestamps are 32-bit and wrap every ~24h at 48kHz.
    // We track the delta from the first timestamp to avoid overflow when
    // multiplying by 1e9, and to correctly handle 32-bit wraparound.
    uint64_t presentationTime = 0;
    if (sdp_.sampleRate > 0) {
        uint32_t firstTs = firstTimestamp_.load(std::memory_order_relaxed);
        if (!newRun && firstTimestampSet_.load(std::memory_order_relaxed)) {
            // Wraparound-safe delta: unsigned subtraction handles 32-bit wrap
            uint32_t delta = timestamp - firstTs;
            // delta is at most 2^32-1 (~4.29e9). At 384kHz that's ~11184s.
            // 4.29e9 * 1e9 = 4.29e18 < UINT64_MAX (1.84e19), so no overflow.
            presentationTime = (static_cast<uint64_t>(delta) * 1000000000ULL) / sdp_.sampleRate;
        } else {
            // First packet of a run — record baseline timestamp
            firstTimestamp_.store(timestamp, std::memory_order_relaxed);
            firstTimestampSet_.store(true, std::memory_order_relaxed);
            presentationTime = 0;
        }
    }

    // Add packet to jitter buffer (lock-free operation)
    // The jitter buffer will handle reordering based on positions
    if (!jitterBuffer_.addPacket(payload, payloadSize, place.position, presentationTime, playing)) {
        // Jitter buffer full or slot already occupied
        stats_.overruns.fetch_add(1, std::memory_order_relaxed);
    }

    // Tell the consume thread, in this order: see consumeLoop()
    if (newRun) runStart_.store(place.position, std::memory_order_relaxed);
    newestPosition_.store(sequence_.newest(), std::memory_order_release);
}

bool RTPReceiver::validatePacket(const RTP::RTPPacket& packet) {
    // Check RTP version (should be 2)
    if (packet.header.version != 2) {
        return false;
    }

    // Check payload type matches SDP
    if (packet.header.payloadType != sdp_.payloadType) {
        return false;
    }

    // Check payload size is reasonable
    if (packet.payloadSize == 0 || packet.payloadSize > 1500) {
        return false;
    }

    return true;
}

void RTPReceiver::readSourceFilters() {
    for (const SDPSourceFilter& filter : sdp_.sourceFilters) {
        if (!filter.appliesTo(sdp_.connectionAddress)) continue;

        std::vector<in_addr_t> addresses;
        bool allReadable = true;
        for (const std::string& source : filter.sources) {
            struct in_addr address{};
            if (inet_pton(AF_INET, source.c_str(), &address) == 1) {
                addresses.push_back(address.s_addr);
            } else {
                allReadable = false;
            }
        }

        if (filter.exclude) {
            excludedSources_.insert(excludedSources_.end(), addresses.begin(), addresses.end());
        } else if (allReadable) {
            includedSources_.insert(includedSources_.end(), addresses.begin(), addresses.end());
        } else {
            // RFC 4570 also allows host names, which nothing here looks up.
            // Holding to a list that can only be read in part would silence a
            // sender the description does name.
            AES67_LOGF("RTPReceiver: source filter '%s' names a source that is not an IPv4 "
                       "address; not filtering by it (stream=%s)",
                       filter.toString().c_str(), sdp_.sessionName.c_str());
        }
    }
}

bool RTPReceiver::takesSource(in_addr_t source) const {
    const auto lists = [source](const std::vector<in_addr_t>& addresses) {
        return std::find(addresses.begin(), addresses.end(), source) != addresses.end();
    };
    return !lists(excludedSources_) && (includedSources_.empty() || lists(includedSources_));
}

void RTPReceiver::writeSilence() {
    const size_t frames = std::min<size_t>(samplesPerPacket_, kMaxFramesPerPacket);
    std::fill_n(audioBuffer_.begin(), frames * sdp_.numChannels, 0.0f);
    mapChannelsToDevice(audioBuffer_.data(), frames);
}

void RTPReceiver::decodeL16(const uint8_t* payload, size_t payloadSize) {
    // L16: 16-bit big-endian signed PCM
    const size_t bytesPerSample = 2;
    const size_t bytesPerFrame = bytesPerSample * sdp_.numChannels;
    const size_t frameCount = payloadSize / bytesPerFrame;

    if (frameCount == 0 || frameCount > kMaxFramesPerPacket) {
        return; // Invalid or excessive frame count
    }

    // Ensure audio buffer is large enough
    const size_t totalSamples = frameCount * sdp_.numChannels;
    if (totalSamples > audioBuffer_.size()) {
        stats_.malformedPackets.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    // Decode big-endian int16 -> float. vDSP-accelerated on Apple, scalar
    // fallback elsewhere, identical result either way (TestPCMCodec).
    // frameCount is derived from payloadSize and bounded above, so
    // totalSamples samples are fully present in the payload.
    decodeL16BE(payload, totalSamples, audioBuffer_.data());

    // Map to device channels
    mapChannelsToDevice(audioBuffer_.data(), frameCount);
}

void RTPReceiver::decodeL24(const uint8_t* payload, size_t payloadSize) {
    // L24: 24-bit big-endian signed PCM
    const size_t bytesPerSample = 3;
    const size_t bytesPerFrame = bytesPerSample * sdp_.numChannels;
    const size_t frameCount = payloadSize / bytesPerFrame;

    if (frameCount == 0 || frameCount > kMaxFramesPerPacket) {
        return; // Invalid or excessive frame count
    }

    // Ensure audio buffer is large enough
    const size_t totalSamples = frameCount * sdp_.numChannels;
    if (totalSamples > audioBuffer_.size()) {
        stats_.malformedPackets.fetch_add(1, std::memory_order_relaxed);
        return;
    }

    // Decode big-endian 24-bit -> float. See decodeL16 above; same split of
    // vectorised arithmetic (vDSP) and scalar byte unpacking, pinned by
    // TestPCMCodec.
    decodeL24BE(payload, totalSamples, audioBuffer_.data());

    // Map to device channels
    mapChannelsToDevice(audioBuffer_.data(), frameCount);
}

size_t RTPReceiver::firstDeviceChannel() const {
    if (mapping_.routes.empty()) return mapping_.deviceChannelStart;

    size_t lowest = 128;
    for (const ChannelRoute& route : mapping_.routes) {
        if (route.deviceChannel < lowest) lowest = route.deviceChannel;
    }
    return lowest;
}

void RTPReceiver::mapChannelsToDevice(const float* interleavedAudio, size_t frameCount) {
    // Validate the block, when the block is what this takes. A routed mapping
    // is checked route by route below, because its channels are not a range.
    if (mapping_.routes.empty()) {
        const size_t deviceChannelEnd = mapping_.deviceChannelStart + sdp_.numChannels;
        if (deviceChannelEnd > 128) {
            return; // Mapping out of range
        }
    }

    // Stack-allocated temporary buffer for de-interleaving, sized by the same
    // bound the decoders enforce.
    if (frameCount > kMaxFramesPerPacket) {
        return;
    }

    float channelBuffer[kMaxFramesPerPacket];

    // Write each stream channel to its mapped device channel
    // This de-interleaves: [ch0_f0, ch1_f0, ch0_f1, ch1_f1, ...]
    //                   → deviceChannels[0]: [ch0_f0, ch0_f1, ...]
    //                   → deviceChannels[1]: [ch1_f0, ch1_f1, ...]

    bool hadUnderrun = false;

    // The samples are passed rather than captured: what this writes has to
    // have been deinterleaved first, and saying so in the signature is the
    // only place that dependency is visible.
    const auto writeTo = [&](size_t deviceChannel, const float* samples) {
        if (deviceChannel >= 128) return;
        const size_t written = deviceChannels_[deviceChannel].write(samples, frameCount);
        if (written < frameCount && !hadUnderrun) {
            // Ring buffer full - count underrun once per packet
            stats_.underruns.fetch_add(1, std::memory_order_relaxed);
            hadUnderrun = true;
        }
    };

    for (size_t streamChannel = 0; streamChannel < sdp_.numChannels; ++streamChannel) {
        if (mapping_.routes.empty()) {
            // Extract this channel from the interleaved stream (deinterleave).
            deinterleaveChannel(interleavedAudio, channelBuffer, frameCount,
                                sdp_.numChannels, streamChannel);
            writeTo(mapping_.deviceChannelStart + streamChannel, channelBuffer);
            continue;
        }

        // Deinterleaved once, however many device channels this one feeds:
        // that is the expensive half, and each of them wants the same buffer.
        // A stream channel with no route is not carried, and is not
        // deinterleaved either.
        bool deinterleaved = false;
        for (const ChannelRoute& route : mapping_.routes) {
            if (route.streamChannel != streamChannel) continue;
            if (!deinterleaved) {
                deinterleaveChannel(interleavedAudio, channelBuffer, frameCount,
                                    sdp_.numChannels, streamChannel);
                deinterleaved = true;
            }
            writeTo(route.deviceChannel, channelBuffer);
        }
    }
}

void RTPReceiver::updateStats(const RTP::SequenceTracker::Result& place, size_t payloadSize) {
    // Atomic operations eliminate need for mutex lock

    // Packet loss is counted here, where the gap is seen, and nowhere else.
    // It is measured from the newest packet and not from the last to arrive:
    // after 10, 12, 11 the next one is 13 and nothing is missing.
    if (place.lost > 0) {
        stats_.packetsLost.fetch_add(place.lost, std::memory_order_relaxed);
    } else if (place.outOfOrder) {
        stats_.outOfOrderPackets.fetch_add(1, std::memory_order_relaxed);
    }

    stats_.packetsReceived.fetch_add(1, std::memory_order_relaxed);
    stats_.bytesReceived.fetch_add(payloadSize, std::memory_order_relaxed);
}

} // namespace AES67
