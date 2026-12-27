// Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.

#include "NetworkEngine/RTP/PacketPacer.h"

#include <utility>

namespace AES67 {

PacketPacer::PacketPacer(ReadClock monotonic, ReadClock reference, int64_t periodNs,
                         int64_t resyncIntervalNs)
    : monotonic_(std::move(monotonic)),
      reference_(std::move(reference)),
      periodNs_(periodNs),
      resyncIntervalNs_(resyncIntervalNs) {}

int64_t PacketPacer::readReference() {
    const auto now = static_cast<int64_t>(reference_());
    referenceLost_ = now == 0;
    return now;
}

void PacketPacer::start() {
    anchorMonotonic_ = static_cast<int64_t>(monotonic_());
    lastResyncMonotonic_ = anchorMonotonic_;
    lastResyncReference_ = readReference();
    lastDeadline_ = anchorMonotonic_;
    periods_ = 0;
    behindNs_ = 0;
    rate_ = 1.0;
}

// If the reference runs slow the measured ratio is greater than one and the
// periods get longer, which is what keeps the packet rate on the reference.
//
// The timeline is re-anchored to the last deadline handed out, not to a fresh
// reading, so the resync itself puts no step in the sequence.
void PacketPacer::resync(int64_t monotonicNow) {
    const int64_t referenceNow = readReference();
    // Both ends of the interval have to be real readings to measure a rate.
    if (referenceNow != 0 && lastResyncReference_ != 0) {
        const int64_t monotonicSpan = monotonicNow - lastResyncMonotonic_;
        const int64_t referenceSpan = referenceNow - lastResyncReference_;
        if (monotonicSpan > 0 && referenceSpan > 0) {
            const double measured =
                static_cast<double>(monotonicSpan) / static_cast<double>(referenceSpan);
            if (measured >= kMinMeasuredRate && measured <= kMaxMeasuredRate) {
                rate_ += kAlpha * (measured - rate_);
            }
        }
    }
    anchorMonotonic_ = lastDeadline_;
    periods_ = 0;
    lastResyncMonotonic_ = monotonicNow;
    lastResyncReference_ = referenceNow;
}

int64_t PacketPacer::nextDeadline() {
    const auto now = static_cast<int64_t>(monotonic_());
    if (now - lastResyncMonotonic_ >= resyncIntervalNs_) {
        resync(now);
    }
    ++periods_;
    const int64_t deadline =
        anchorMonotonic_ +
        static_cast<int64_t>(static_cast<double>(periods_ * periodNs_) * rate_);
    behindNs_ = now > deadline ? now - deadline : 0;
    lastDeadline_ = deadline;
    return deadline;
}

} // namespace AES67
