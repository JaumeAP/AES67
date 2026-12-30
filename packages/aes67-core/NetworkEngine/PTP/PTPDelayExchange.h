//
// PTPDelayExchange.h
// AES67 Core
//
// The Sync and Delay_Req exchanges a slave has in flight with its parent, and
// the arithmetic of the path delay (IEEE 1588-2008 sec 11.2 and 11.3). One
// object for both: a Delay_Req takes the last Sync with it.
//
// Who the message is from and whether it is well formed is the caller's.
//
// Freestanding: no clock, no lock, no allocation. One thread at a time.
//
#pragma once

#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <cmath>
#include <cstdint>
#include <numeric>
#include <optional>

namespace AES67 {

/// A Sync whose t1 and t2 are both known, t1 with the corrections already
/// added. Kept as one value so that a t2 is never paired with the t1 of
/// another Sync.
struct PTPSyncTimes {
    int64_t t1Ns{0};
    int64_t t2Ns{0};
};

/// A Delay_Req that has been answered, and the Sync it came after.
struct PTPDelayTimes {
    PTPSyncTimes sync;
    int64_t t3Ns{0};
    int64_t t4Ns{0};

    /// `rate` is how fast the offset grows, ns of offset for each of the
    /// slave's clock. Between t2 and t3 it has gone on drifting, and half of
    /// that would count as delay: 12.5 us at 200 ppm when the request leaves
    /// one Sync later. Always with the same sign, so the least of several
    /// would not take it out.
    ///
    /// The midpoint and not (a + b) / 2: the sum can pass 64 bits when a wrong
    /// master is centuries away.
    int64_t meanPathDelayNs(double rate) const {
        const double drifted = rate * static_cast<double>(t3Ns - sync.t2Ns);
        return std::midpoint(sync.t2Ns - sync.t1Ns, t4Ns - t3Ns) +
               std::llround(drifted / 2.0);
    }
};

class PTPDelayExchange {
public:
    /// A Sync that arrived at `t2Ns`. A two-step one is complete with its
    /// Follow_Up; a one-step one carries t1 itself, in `originNs`, which is
    /// nothing when its timestamp is unusable.
    std::optional<PTPSyncTimes> sync(uint16_t sequenceId, int64_t t2Ns, int64_t correctionField,
                                     bool twoStep, std::optional<int64_t> originNs) {
        syncSequenceId_ = sequenceId;
        t2Ns_ = t2Ns;
        syncCorrection_ = correctionField;
        waitingForFollowUp_ = twoStep;
        if (twoStep) return std::nullopt;
        return complete(originNs, 0);
    }

    /// The sequence is enough to pair it: both come from the parent, and a new
    /// parent clears the wait.
    std::optional<PTPSyncTimes> followUp(uint16_t sequenceId, std::optional<int64_t> originNs,
                                         int64_t correctionField) {
        if (!waitingForFollowUp_ || sequenceId != syncSequenceId_) return std::nullopt;
        waitingForFollowUp_ = false;
        return complete(originNs, correctionField);
    }

    /// The sequence id of a Delay_Req that leaves now, or nothing while there
    /// is no complete Sync to measure its answer with. `now` gives t3 and is
    /// read once, last.
    template <class Now>
    std::optional<uint16_t> request(const Now& now) {
        if (!lastSync_) return std::nullopt;
        // Pre-increment: the id held is the one sent.
        ++requestSequenceId_;
        requestSync_ = *lastSync_;
        waitingForResponse_ = true;
        t3Ns_ = static_cast<int64_t>(now());
        return requestSequenceId_;
    }

    /// The answer to the request in flight, for this port. `t4Ns`, with the
    /// correction taken off, is nothing when its timestamp is zero.
    std::optional<PTPDelayTimes> response(uint16_t sequenceId, std::optional<int64_t> t4Ns) {
        if (!waitingForResponse_ || sequenceId != requestSequenceId_) return std::nullopt;
        waitingForResponse_ = false;
        if (!t4Ns) return std::nullopt;
        return PTPDelayTimes{requestSync_, t3Ns_, *t4Ns};
    }

    /// The request in flight is not waited for any more.
    void dropRequest() { waitingForResponse_ = false; }

    /// The parent is gone, and with it every Sync and every answer. The
    /// sequence ids go on, so that a late answer matches no new request.
    void forget() {
        waitingForFollowUp_ = false;
        waitingForResponse_ = false;
        lastSync_.reset();
    }

private:
    /// t1 is the origin timestamp plus the correctionField of the Sync and, in
    /// two-step, of the Follow_Up (IEEE 1588-2008 sec 11.2).
    std::optional<PTPSyncTimes> complete(std::optional<int64_t> originNs, int64_t followUp) {
        if (!originNs) return std::nullopt;
        lastSync_ = PTPSyncTimes{*originNs + ptpCorrectionToNanoseconds(syncCorrection_, followUp),
                                 t2Ns_};
        return lastSync_;
    }

    uint16_t syncSequenceId_{0};
    int64_t t2Ns_{0};
    int64_t syncCorrection_{0};  ///< correctionField of the Sync
    bool waitingForFollowUp_{false};
    std::optional<PTPSyncTimes> lastSync_;  ///< the last one complete

    uint16_t requestSequenceId_{0};
    int64_t t3Ns_{0};
    bool waitingForResponse_{false};
    PTPSyncTimes requestSync_;  ///< the Sync that preceded that Delay_Req
};

}  // namespace AES67
