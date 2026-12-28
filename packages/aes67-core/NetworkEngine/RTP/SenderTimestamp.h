//
// SenderTimestamp.h
// AES67 Core
//
// The RTP timestamp of the next packet to send, tied to a reference clock.
//
// "a=mediaclk:direct" (RFC 7273 sec 5.2) promises that the timestamp is the
// reference clock in samples. Between corrections it only counts samples; this
// takes it from the clock again when the count can no longer be right:
//
//   - at the first lock, when sending began before the clock was locked;
//   - when it is further from the clock than kBoundPackets packets, or than
//     one millisecond if that is more, at kConfirmations checks in a row. A
//     receiver need only buffer three packet times (AES67-2018), so past that
//     the audio may fall outside what it holds. The confirmations are there
//     because until a slave suspects that a clock was set, a step of the local
//     clock looks like one of the master. From then on it gives no time until
//     it knows (PTPOffsetTracker::inDoubt), and the count goes on. It takes
//     three Syncs for that, 375 ms at the media profile's 8 a second, or the
//     first one after the step when they are 200 ms apart or more, which is up
//     to 1 s away at one a second; and the PTP daemon's word takes 375 ms more
//     to get here. That is what the two seconds are for. With a Sync every 2 s,
//     the slowest AES67-2018 allows, they are not always enough: the timestamp
//     may move, and back.
//
// Freestanding: the caller reads the clocks. No allocation and no lock. One
// thread at a time calls it.
//
#pragma once

#include "NetworkEngine/RTP/MediaClock.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <optional>

namespace AES67 {
namespace RTP {

class SenderTimestamp {
public:
    static constexpr uint32_t kChecksPerSecond = 10;
    static constexpr uint32_t kConfirmations = 20;
    static constexpr uint32_t kBoundPackets = 3;

    enum class Change {
        None,
        Locked,   ///< taken from the reference clock for the first time
        Stepped,  ///< taken again: it was out of bounds and stayed there
    };

    /// `offset` is the one in a=mediaclk:direct=<offset>.
    SenderTimestamp(uint32_t sampleRate, uint32_t samplesPerPacket, uint32_t offset)
        : sampleRate_(sampleRate)
        , samplesPerPacket_(samplesPerPacket)
        , offset_(offset)
        , bound_(std::max(kBoundPackets * samplesPerPacket, sampleRate / 1000))
        , packetsPerCheck_(std::max<uint32_t>(
              sampleRate / kChecksPerSecond / std::max<uint32_t>(samplesPerPacket, 1), 1)) {}

    /// `referenceNs` is the reference clock when the first packet leaves,
    /// nothing while it is not locked; `systemNs` is what stands in for it.
    void start(std::optional<uint64_t> referenceNs, uint64_t systemNs) {
        locked_ = referenceNs.has_value();
        timestamp_ = at(referenceNs.value_or(systemNs));
        packetsSinceCheck_ = 0;
        outOfBounds_ = 0;
        correction_ = 0;
    }

    /// The timestamp of the packet about to leave.
    uint32_t current() const { return timestamp_; }

    void advance() { timestamp_ += samplesPerPacket_; }

    /// Asked once per packet; true when it is time to read the clock and call
    /// check().
    bool checkDue() {
        if (++packetsSinceCheck_ < packetsPerCheck_) return false;
        packetsSinceCheck_ = 0;
        return true;
    }

    /// `referenceNs` is the reference clock when the packet about to leave was
    /// due. Nothing means it cannot be read now, and the count goes on.
    Change check(std::optional<uint64_t> referenceNs) {
        if (!referenceNs) return Change::None;

        const uint32_t wanted = at(*referenceNs);
        const int64_t error = static_cast<int32_t>(wanted - timestamp_);
        if (locked_) {
            if (std::llabs(error) <= bound_) {
                outOfBounds_ = 0;
                return Change::None;
            }
            if (++outOfBounds_ < kConfirmations) return Change::None;
        }

        const Change change = locked_ ? Change::Stepped : Change::Locked;
        locked_ = true;
        outOfBounds_ = 0;
        correction_ = error;
        timestamp_ = wanted;
        return change;
    }

    /// Whether the reference clock has ever been behind this timestamp.
    bool locked() const { return locked_; }

    /// Samples the last change moved the timestamp by.
    int64_t correction() const { return correction_; }

private:
    uint32_t at(uint64_t timeNs) const {
        return MediaClock::rtpTimestampAt(timeNs, sampleRate_, offset_);
    }

    uint32_t sampleRate_;
    uint32_t samplesPerPacket_;
    uint32_t offset_;
    int64_t bound_;
    uint32_t packetsPerCheck_;

    bool locked_{false};
    uint32_t timestamp_{0};
    uint32_t packetsSinceCheck_{0};
    uint32_t outOfBounds_{0};
    int64_t correction_{0};
};

}  // namespace RTP
}  // namespace AES67
