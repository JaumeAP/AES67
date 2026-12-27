//
// PlayoutCursor.h
// AES67 Core
//
// What the playing thread does at each packet time: wait for the cushion,
// report an underrun, or play the next position. SequenceTracker hands the
// positions out on the receiving side; they are contiguous whatever the sender
// does, so this knows nothing about sequence numbers, sources or restarts.
//
// Freestanding: no clock, no allocation, no lock. One thread calls it.
//
#pragma once

#include <algorithm>
#include <cstdint>

namespace AES67 {
namespace RTP {

class PlayoutCursor {
public:
    enum class Action {
        Wait,      ///< the cushion is still filling
        Underrun,  ///< nothing has arrived for the position wanted next
        Play,      ///< take `position`, or put silence in its place
    };

    struct Step {
        Action action{Action::Wait};
        uint64_t position{0};  ///< for Play
        bool skipped{false};   ///< positions were given up to catch up
        uint64_t waiting{0};   ///< how many were received and not taken yet
    };

    /// `cushion` is how many packets have to be waiting before a run is
    /// played, at least one; `capacity` how many the jitter buffer holds, at
    /// least the cushion.
    explicit PlayoutCursor(uint64_t cushion = 1, uint64_t capacity = 1)
        : cushion_(std::max<uint64_t>(cushion, 1))
        , capacity_(std::max(capacity, cushion_)) {}

    /// `newest` is the newest position received, 0 before the first packet;
    /// `runStart` the position where the latest run of packets begins.
    Step next(uint64_t newest, uint64_t runStart) {
        Step step;
        uint64_t waiting = newest >= next_ ? newest - next_ + 1 : 0;

        // More behind than the buffer has slots: the newest packets are being
        // turned away for want of one, and playing on would only reach the
        // holes they left. Step up to the usual cushion.
        if (waiting > capacity_) {
            next_ = newest - cushion_ + 1;
            waiting = cushion_;
            step.skipped = true;
        }
        step.waiting = waiting;

        // A new run needs a cushion of its own, once the old one is played.
        if (runStart != runSeen_ && next_ >= runStart) {
            runSeen_ = runStart;
            filling_ = true;
        }
        if (filling_ && waiting < cushion_) return step;
        filling_ = false;

        if (waiting == 0) {
            // Stay where we are: the packet may still arrive, and then it is
            // played. If it was lost, the packet after it will show that, and
            // its place is filled then, once.
            step.action = Action::Underrun;
            return step;
        }

        step.action = Action::Play;
        step.position = next_++;
        return step;
    }

    /// The position wanted next. Every one before it is settled.
    uint64_t playing() const { return next_; }

private:
    uint64_t cushion_;
    uint64_t capacity_;
    uint64_t next_{1};
    uint64_t runSeen_{0};
    bool filling_{true};
};

}  // namespace RTP
}  // namespace AES67
