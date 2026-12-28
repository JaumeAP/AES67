//
// ExternalReference.h
// AES67 Linux PTP daemon
// One pulse per second, stamped by the clock that stamps the packets.
//
// This is the whole difference between a grandmaster that is merely precise
// and one that is right. Without it the NIC's clock free-runs on its crystal:
// every device on the network agrees with it to the nanosecond and the whole
// network drifts together, away from the studio.
//
// The edge has to be stamped by the PHC and not by the kernel. Linux offers
// that through PTP_EXTTS_REQUEST on the PHC descriptor, which is a separate
// capability from stamping packets: a NIC can do one and not the other, and
// the count is in PTP_CLOCK_GETCAPS. When it is zero there is no path, and
// this says so rather than quietly stamping against CLOCK_REALTIME through
// /dev/pps, which would mean disciplining one clock and announcing another.
//
// What the edges do to the clock is ReferenceLoop.h, which knows no Linux.
//
#pragma once

#include "ReferenceLoop.h"

#include <cstdint>
#include <string>

namespace AES67::LinuxPtpd {

class PhcClock;

class ExternalReference : public PulseInput {
public:
    /// Asks the PHC for external timestamps on `channel`, taking them from
    /// `pin` when the clock has pins to choose from. False with `error` set
    /// when the clock offers none, which is a fact about the board rather
    /// than a failure of this daemon.
    ///
    /// They are never turned off again, not even on the way out: the CM5's
    /// driver waits for its own worker with a lock held that the worker may
    /// be waiting for, and then the clock is gone until the next boot. Turning
    /// them on while they are on is the same path, so a pin that already has
    /// the function is left alone and mayBeArmed() says so: whoever owns the
    /// loop listens first (ReferenceLoop::restart).
    bool enable(PhcClock& clock, unsigned int channel, unsigned int pin, std::string& error);

    /// The pin was ours before we asked: the edges may be coming already.
    bool mayBeArmed() const { return mayBeArmed_; }

    /// The frequency the clock is running at, from whoever steered it last.
    double currentFrequency() const;

    // PulseInput.
    bool nextEdge(uint64_t& edgeNs) override;
    bool stepClock(int64_t ns) override;
    bool setFrequency(double nsPerSecond) override;
    void arm() override;

private:
    bool request(std::string& error);
    bool assignPin(unsigned int pin, int pinCount, std::string& error);

    PhcClock* clock_ = nullptr;
    unsigned int channel_ = 0;
    bool mayBeArmed_ = false;
};

}  // namespace AES67::LinuxPtpd
