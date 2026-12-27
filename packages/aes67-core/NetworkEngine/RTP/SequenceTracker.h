//
// SequenceTracker.h
// AES67 Core
//
// Where each received RTP packet belongs on the receiver's own time line.
//
// A sequence number says where a packet stands among its sender's, and only
// for as long as that sender goes on counting: it wraps at 65536, and a sender
// that restarts begins again anywhere (RFC 3550 sec 5.1 asks for a random
// start). A receiver that plays "the number after the last one" is therefore
// silent for ever after a restart, because both sides then advance at the same
// pace and never meet.
//
// So the network thread turns every sequence number into a position: a 64-bit
// count that only goes up, never wraps in practice, and is contiguous across a
// restart. The playing thread asks for one position after the next and needs
// to know nothing about sequence numbers, sources or restarts. The rules are
// RFC 3550's, appendix A.1 for the sequence and sec 8.2 for the source, with
// two departures from A.1, which counts packets and does not play them:
//
//   - A.1 takes any step forward under MAX_DROPOUT as loss. Here one longer
//     than the player's cushion restarts the run at once, because filling it
//     would be silence on top of the silence already heard.
//   - A.1 ignores any step back of up to MAX_MISORDER. Here one that is
//     further back than the cushion, too late to play, restarts the run at the
//     second packet in a row, because a sender that went back a little would
//     otherwise not be heard until it had caught up. Packets whose RTP
//     timestamp is as old as their sequence number are left out of this: they
//     are late, however many come together.
//
// Freestanding: no clock of its own (the caller passes the time), no
// allocation, no lock. One thread, the one that receives, calls it.
//
#pragma once

#include "NetworkEngine/RTP/RTPHeader.h"

#include <cstdint>

namespace AES67 {
namespace RTP {

class SequenceTracker {
public:
    /// RFC 3550 A.1's MAX_DROPOUT: a step forward shorter than this needs no
    /// confirmation. It is loss up to the cushion and a restart past it. A
    /// longer one is a restart if the next packet confirms it.
    static constexpr uint16_t kMaxDropout = 3000;

    /// RFC 3550 A.1's MAX_MISORDER: a packet less far back than this may be a
    /// late one. Further back it can only be a restart.
    static constexpr uint16_t kMaxMisorder = 100;

    /// How long the source being played has to have said nothing before
    /// another SSRC is taken in its place. At AES67's packet times that is 25
    /// packets or more, which no live sender leaves out.
    static constexpr int64_t kSourceTimeoutNs = 100'000'000;

    enum class Verdict {
        Play,         ///< belongs at `position`
        Restart,      ///< belongs at `position`, which starts a new run
        Late,         ///< a duplicate, or its place has already been played
        Suspect,      ///< far from the run; a second one in a row restarts it
        OtherSource,  ///< another SSRC while the current one is alive
    };

    struct Result {
        Verdict verdict{Verdict::Late};
        uint64_t position{0};    ///< for Play and Restart
        uint16_t lost{0};        ///< packets missing just before this one
        bool outOfOrder{false};  ///< it is behind the newest received

        bool plays() const { return verdict == Verdict::Play || verdict == Verdict::Restart; }
    };

    /// `bridgeable` is the longest run of missing packets that is waited for
    /// and filled with silence: the receiver's cushion, in packets. A shorter
    /// loss is over before the player reaches it, so filling it costs no
    /// delay. A longer one has already run the player dry, and filling it as
    /// well would add the same silence a second time and keep it as latency
    /// for good; the run restarts at once instead.
    ///
    /// `samplesPerPacket` is what the RTP timestamp goes up by.
    explicit SequenceTracker(uint32_t bridgeable = 0, uint32_t samplesPerPacket = 0)
        : bridgeable_(bridgeable), samplesPerPacket_(samplesPerPacket) {}

    /// `playing` is the position the player asks for next.
    Result track(uint32_t ssrc, uint16_t sequence, uint32_t timestamp, int64_t nowNs,
                 uint64_t playing) {
        if (!started_) return restart(ssrc, sequence, timestamp, nowNs, 0);

        const bool silent = nowNs - lastHeardNs_ >= kSourceTimeoutNs;
        if (ssrc != ssrc_) {
            if (!silent) return {Verdict::OtherSource, 0, 0, false};
            return restart(ssrc, sequence, timestamp, nowNs, 0);
        }
        lastHeardNs_ = nowNs;

        if (sequence == newestSequence_) return {Verdict::Late, 0, 0, true};

        const SequenceGap gap =
            sequenceGap(static_cast<uint16_t>(newestSequence_ + 1), sequence);
        if (!gap.outOfOrder && gap.lost + 1 < kMaxDropout) {
            // The second half: the sender paused long enough for everything it
            // had sent to be played. Whatever it resumes with needs a cushion
            // again, as the first packet did.
            const bool ranDry = silent && playing > newest_;
            if (gap.lost > bridgeable_ || ranDry) {
                return restart(ssrc, sequence, timestamp, nowNs, gap.lost);
            }

            suspecting_ = false;
            newestSequence_ = sequence;
            newestTimestamp_ = timestamp;
            newest_ += gap.lost + 1u;
            return {Verdict::Play, newest_, gap.lost, false};
        }

        const uint16_t behind = static_cast<uint16_t>(newestSequence_ - sequence);
        if (behind < kMaxMisorder) {
            if (newest_ >= runStart_ + behind && newest_ - behind >= playing) {
                suspecting_ = false;
                return {Verdict::Play, newest_ - behind, 0, true};
            }
            // As old by its timestamp as by its number: sent back then.
            const bool sentLongAgo =
                newestTimestamp_ - timestamp == behind * samplesPerPacket_;
            if (behind <= bridgeable_ || sentLongAgo) return {Verdict::Late, 0, 0, true};
        }

        if (suspecting_ && sequence == suspectedNext_) {
            return restart(ssrc, sequence, timestamp, nowNs, 0);
        }
        suspecting_ = true;
        suspectedNext_ = static_cast<uint16_t>(sequence + 1);
        return {Verdict::Suspect, 0, 0, behind < kMaxMisorder};
    }

    /// The highest position given out, 0 before the first packet.
    uint64_t newest() const { return newest_; }

private:
    /// The new run begins right after the old one, so what is still buffered
    /// of the old one is played out and the new one follows it with nothing
    /// to skip.
    Result restart(uint32_t ssrc, uint16_t sequence, uint32_t timestamp, int64_t nowNs,
                   uint16_t lost) {
        started_ = true;
        suspecting_ = false;
        ssrc_ = ssrc;
        lastHeardNs_ = nowNs;
        newestSequence_ = sequence;
        newestTimestamp_ = timestamp;
        runStart_ = ++newest_;
        return {Verdict::Restart, newest_, lost, false};
    }

    uint32_t bridgeable_;
    uint32_t samplesPerPacket_;
    bool started_{false};
    bool suspecting_{false};
    uint16_t suspectedNext_{0};
    uint16_t newestSequence_{0};
    uint32_t newestTimestamp_{0};
    uint32_t ssrc_{0};
    int64_t lastHeardNs_{0};
    uint64_t newest_{0};
    uint64_t runStart_{0};
};

}  // namespace RTP
}  // namespace AES67
