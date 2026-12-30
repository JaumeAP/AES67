//
// PTPPeerDelayExchange.h
// AES67 Core
//
// The Pdelay exchange a port has in flight with its neighbour, and the link
// delay it gives (IEEE 1588-2008 sec 11.4):
//
//   meanLinkDelay = ((t4 - t1) - (t3 - t2) - corrections) / 2
//
// Who the message is from and whether it is well formed is the caller's.
//
// Freestanding: no clock, no lock, no allocation. One thread at a time.
//
#pragma once

#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <cstdint>
#include <optional>

namespace AES67 {

/// An answer that belongs to the request in flight.
struct PTPPeerAnswer {
    /// Set when this answer completed the exchange. It may be no delay at all
    /// (negative), which is the filter's to judge.
    std::optional<int64_t> linkDelayNs;
};

class PTPPeerDelayExchange {
public:
    /// The sequence id of a Pdelay_Req that leaves now. `now` gives t1 and is
    /// read once, last. The request before is not waited for any more.
    template <class Now>
    uint16_t request(const Now& now) {
        ++sequenceId_;
        t4Ns_ = 0;
        waitingForResponse_ = true;
        waitingForFollowUp_ = false;
        t1Ns_ = static_cast<int64_t>(now());
        return sequenceId_;
    }

    /// The request did not leave.
    void dropRequest() { waitingForResponse_ = false; }

    /// A Pdelay_Resp for this port. A one-step responder folded its turnaround
    /// into the correction field and completes the exchange; a two-step one
    /// sends a Follow_Up. Nothing when it answers no request in flight.
    std::optional<PTPPeerAnswer> response(uint16_t sequenceId, const PTPPortIdentity& responder,
                                          int64_t t2Ns, int64_t t4Ns, int64_t correctionField,
                                          bool twoStep) {
        if (!waitingForResponse_ || sequenceId != sequenceId_) return std::nullopt;
        t2Ns_ = t2Ns;
        t4Ns_ = t4Ns;
        responseCorrection_ = correctionField;
        responder_ = responder;
        waitingForResponse_ = false;
        waitingForFollowUp_ = twoStep;
        if (twoStep) return PTPPeerAnswer{};
        return PTPPeerAnswer{linkDelay(0, 0)};
    }

    /// The Pdelay_Resp_Follow_Up. Its t3 is by the clock that gave t2: where
    /// two ports answer the same request, that of the other one is another
    /// clock's, and is not taken.
    std::optional<PTPPeerAnswer> followUp(uint16_t sequenceId, const PTPPortIdentity& responder,
                                          int64_t t3Ns, int64_t correctionField) {
        if (!waitingForFollowUp_ || sequenceId != sequenceId_) return std::nullopt;
        if (!(responder == responder_)) return std::nullopt;
        waitingForFollowUp_ = false;
        return PTPPeerAnswer{linkDelay(t3Ns - t2Ns_, correctionField)};
    }

private:
    std::optional<int64_t> linkDelay(int64_t turnaroundNs, int64_t followUpCorrection) const {
        if (t1Ns_ == 0 || t4Ns_ == 0) return std::nullopt;
        const int64_t correctionNs =
            ptpCorrectionToNanoseconds(responseCorrection_, followUpCorrection);
        return ((t4Ns_ - t1Ns_) - turnaroundNs - correctionNs) / 2;
    }

    uint16_t sequenceId_{0};
    int64_t t1Ns_{0};
    int64_t t2Ns_{0};
    int64_t t4Ns_{0};
    int64_t responseCorrection_{0};
    PTPPortIdentity responder_;  ///< who sent the Pdelay_Resp
    bool waitingForResponse_{false};
    bool waitingForFollowUp_{false};
};

}  // namespace AES67
