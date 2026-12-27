// Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.
//
// PacketPacer.h
// When to send the next RTP packet, on the PTP clock's rate.
//
#pragma once

#include <cstdint>
#include <functional>

namespace AES67 {

/// The timeline a sender wakes on. It counts periods on the monotonic clock,
/// because that is the clock a thread can sleep against, and stretches or
/// shrinks the period by a filtered estimate of how fast the reference clock
/// (the NIC's PTP hardware clock, normally) runs against it. The filter is
/// what stops a momentary slip of the reference from reaching the packets.
///
/// Every resync re-anchors the timeline to the deadline it just emitted and
/// measures the rate only since the previous resync. Measured against the
/// pacer's whole lifetime instead, a routine correction would be multiplied
/// by every period since start().
///
/// No clock of its own and no allocation after construction. One thread.
class PacketPacer {
public:
    /// A clock reading in nanoseconds. Zero means the clock could not be
    /// read, which is what PTPClockSource implementations return.
    using ReadClock = std::function<uint64_t()>;

    PacketPacer(ReadClock monotonic, ReadClock reference, int64_t periodNs,
                int64_t resyncIntervalNs = 1'000'000'000);

    /// Reads both clocks and anchors the timeline. Call once, before the
    /// first nextDeadline().
    void start();

    /// The monotonic instant to wake at for the next packet.
    int64_t nextDeadline();

    /// Monotonic time per unit of reference time, filtered.
    double rate() const { return rate_; }

    /// How late the last nextDeadline() call was; 0 when it was in time.
    int64_t behindNs() const { return behindNs_; }

    /// True while the reference cannot be read. The pacer goes on at the last
    /// known rate; whether to keep sending is the caller's decision.
    bool referenceLost() const { return referenceLost_; }

private:
    void resync(int64_t monotonicNow);
    int64_t readReference();

    ReadClock monotonic_;
    ReadClock reference_;
    const int64_t periodNs_;
    const int64_t resyncIntervalNs_;

    // A step in the reference is absorbed over roughly twenty resyncs.
    static constexpr double kAlpha = 0.05;

    // The band a measured ratio has to fall in before it is treated as a rate
    // and not as a step. Two running clocks differ by parts per million, so
    // anything outside a thousandth is the reference having jumped. Not
    // wider: a tenth either way would let a 111 ms step through as a rate and
    // pace half a per cent wrong until the filter recovered.
    static constexpr double kMinMeasuredRate = 0.999;
    static constexpr double kMaxMeasuredRate = 1.001;

    int64_t anchorMonotonic_ = 0;
    int64_t lastResyncMonotonic_ = 0;
    int64_t lastResyncReference_ = 0;
    int64_t lastDeadline_ = 0;
    int64_t periods_ = 0;
    int64_t behindNs_ = 0;
    double rate_ = 1.0;
    bool referenceLost_ = false;
};

} // namespace AES67
