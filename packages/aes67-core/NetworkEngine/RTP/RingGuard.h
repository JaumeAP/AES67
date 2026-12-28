//
// RingGuard.h
// AES67 Core
//
// What the playing thread does when the device's ring runs out of samples or
// out of room.
//
// The sender writes at its clock's rate and the device reads at its own, and
// nothing here resamples, so the ring drifts to one end or the other sooner or
// later: at 100 ppm and 48 kHz, 4.8 samples a second. Left alone it stays at
// that end, where every packet that is a little late is a gap and every one a
// little early is cut, for as long as the stream lasts. So the ring is put
// back in the middle in one go, which is one interruption that is counted,
// and then none until the drift has crossed half of the room again.
//
// The middle is where the ring has as much to spare below what a read leaves
// behind as above what it finds. That depends on how much the device reads at
// a time, which is seen from here as the level going down between two writes.
//
// What waits in the ring is latency, so a ring is not filled just because it is
// large: the room used is two reads, and 2048 frames at least. The ring has to
// hold that much for a device that reads much at a time. Several reads between
// two writes look like one, so it takes two in a row to make the room larger:
// a reader that was held up once is not one that reads much.
//
// A read that empties a full ring may have wanted more than there was, so the
// sizes seen until then are forgotten. From there until two reads in a row have
// left something behind, the room is the whole ring, as it is after the very
// first read; before that one it is 2048 frames.
//
// Freestanding: no clock, no allocation, no lock. One thread calls it.
//
#pragma once

#include <algorithm>
#include <cstddef>

namespace AES67 {
namespace RTP {

/// What a reader wants of a ring, when it says so instead of being watched. All
/// that is said below of finding out how much it reads is then left out.
struct RingLimits {
    size_t left{0};  ///< after a read, on average
    size_t room{0};  ///< there may be at all; 0: not said
    bool operator==(const RingLimits&) const = default;
};

class RingGuard {
public:
    struct Step {
        size_t silence{0};     ///< frames of silence to write first
        bool drop{false};      ///< leave this packet out
        bool underrun{false};  ///< the ring ran out, for the first time since
        bool overrun{false};   ///< the ring ran full, for the first time since
    };

    /// How full a ring may get for a reader that takes `block` frames at a time,
    /// once that is known and if the ring holds as much.
    static constexpr size_t roomFor(size_t block) { return std::max(kLeastRoom, 2 * block); }

    /// `capacity` is how many frames the ring holds.
    explicit RingGuard(size_t capacity = 0, RingLimits limits = {})
        : capacity_(capacity), limits_(limits) {}

    /// Before writing `frames` to a ring that holds `level`.
    Step next(size_t level, size_t frames) {
        Step step;
        const bool wasRead = level < expected_;
        beingRead_ = beingRead_ || wasRead;
        if (wasRead && level > 0) {
            // Something was left behind, so this was the size of a whole read.
            const size_t before = block_;
            block_ = expected_ - level;
            largest_ = std::max(largest_, std::min(before, block_));
            wholeReads_ = std::min(wholeReads_ + 1, kConvinced);
        } else if (wasRead && dropping_) {
            // It was full and one read emptied it: that read may have wanted
            // more, and what is known is of a device that read less.
            block_ = 0;
            largest_ = 0;
        }

        // All of it once somebody reads and nobody knows yet how much at a
        // time. Not before: what waits for the first read is played late.
        const bool unknown = beingRead_ && largest_ == 0;
        const bool said = limits_.room > 0;
        const size_t learned = unknown ? capacity_ : roomFor(largest_);
        const size_t room = std::min(capacity_, said ? limits_.room : learned);
        const size_t margin = said ? limits_.left : (room - std::min(block_, room)) / 2;

        if (dropping_) {
            dropping_ = level > margin && (dropped_ < margin || level + frames > room);
        } else if (level + frames > room) {
            dropping_ = true;
            dropped_ = 0;
            step.overrun = true;
        } else if (wasRead && level < frames && level < margin && wholeReads_ == kConvinced) {
            step.silence = margin - level;
            step.underrun = true;
            wholeReads_ = 0;
        }
        // A reader that takes whatever there is, however little, never leaves
        // anything and wants nothing put in front of the next packet.
        if (wasRead && level == 0) wholeReads_ = 0;

        step.drop = dropping_;
        if (step.drop) {
            dropped_ += frames;
            expected_ = level;
        } else {
            expected_ = level + step.silence + frames;
        }
        return step;
    }

private:
    /// Whole reads in a row that show a device reading in blocks. One can be
    /// a reader caught between two of its reads.
    static constexpr int kConvinced = 2;

    static constexpr size_t kLeastRoom = 2048;

    size_t capacity_;
    RingLimits limits_;
    size_t expected_{0};  ///< the level if nobody has read since the last write
    bool beingRead_{false};
    size_t block_{0};     ///< the last whole read
    size_t largest_{0};   ///< the largest two in a row, since it last forgot
    int wholeReads_{0};
    bool dropping_{false};
    size_t dropped_{0};
};

}  // namespace RTP
}  // namespace AES67
