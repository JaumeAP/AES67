//
// RateMatcher.h
// AES67 Core
//
// How much faster or slower than the packet rate the playing thread runs, so
// that the cushion stays the size it was asked to be.
//
// That thread stands between two buffers: it takes packets from the jitter
// buffer and writes their samples to the device's ring. What the two hold
// together is what has been received and not yet read, and nothing this thread
// does changes that; its rate only moves samples from one to the other. So it
// regulates one of them, and the jitter buffer is the one that has to hold
// something: without a cushion there, the next late packet is a gap. Any
// difference between the sender's clock and the reader's then shows in the
// ring, which RingGuard looks after.
//
// Freestanding: no clock, no allocation, no lock. One thread calls it.
//
#pragma once

#include <algorithm>
#include <cstdint>

namespace AES67 {
namespace RTP {

class RateMatcher {
public:
    /// Packets averaged before the rate is changed. A single count says more
    /// about when that packet arrived than about the rate.
    static constexpr uint32_t kWindowPackets = 48;

    /// How far the rate may go from the packet rate: 0.5%.
    static constexpr double kMaxAdjustment = 0.005;

    /// Of the packet time, for each packet more or less than the cushion. One
    /// packet out is made good over about a thousand, which is slow enough
    /// for the average above to follow and far beyond any clock's drift.
    static constexpr double kGain = 0.001;

    /// `cushion` is how many packets should be waiting.
    explicit RateMatcher(uint64_t cushion = 1) : cushion_(static_cast<double>(cushion)) {}

    /// How many packets were waiting when one was due. Not while a cushion is
    /// still filling: that says nothing about the rate.
    void observe(uint64_t waiting) {
        sum_ += waiting;
        if (++observed_ < kWindowPackets) return;

        // More waiting than there should be: a shorter interval takes them
        // out sooner.
        const double excess = static_cast<double>(sum_) / kWindowPackets - cushion_;
        adjustment_ = std::clamp(-kGain * excess, -kMaxAdjustment, kMaxAdjustment);
        sum_ = 0;
        observed_ = 0;
    }

    /// What to add to the packet interval, as a fraction of it.
    double adjustment() const { return adjustment_; }

private:
    double cushion_;
    double adjustment_{0.0};
    uint64_t sum_{0};
    uint32_t observed_{0};
};

}  // namespace RTP
}  // namespace AES67
