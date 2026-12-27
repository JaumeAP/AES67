//
// PlayoutSchedule.h
// AES67 Core
//
// Each turn of the playing thread: what to do now, and how long until the next
// turn. PlayoutCursor answers the first and RateMatcher the second, and how one
// feeds the other is this class, so that the thread that plays and the suite
// that counts through ten minutes of it run the same thing.
//
// Freestanding: no clock, no allocation, no lock. One thread calls it.
//
#pragma once

#include "NetworkEngine/RTP/PlayoutCursor.h"
#include "NetworkEngine/RTP/RateMatcher.h"

#include <chrono>
#include <cstdint>

namespace AES67 {
namespace RTP {

class PlayoutSchedule {
public:
    struct Turn {
        PlayoutCursor::Step step;
        std::chrono::nanoseconds untilNext{0};  ///< from when this turn was due
    };

    /// `cushion` and `capacity` as PlayoutCursor takes them; `packetTime` is
    /// how long one packet lasts.
    PlayoutSchedule(uint64_t cushion, uint64_t capacity, std::chrono::nanoseconds packetTime)
        : cursor_(cushion, capacity), rate_(cushion), packetTime_(packetTime) {}

    /// `newest` and `runStart` as PlayoutCursor::next() takes them.
    Turn next(uint64_t newest, uint64_t runStart) {
        Turn turn;
        turn.step = cursor_.next(newest, runStart);
        // A cushion that is still filling says nothing about the rate.
        if (turn.step.action != PlayoutCursor::Action::Wait) rate_.observe(turn.step.waiting);
        turn.untilNext = std::chrono::nanoseconds(static_cast<int64_t>(
            static_cast<double>(packetTime_.count()) * (1.0 + rate_.adjustment())));
        return turn;
    }

    /// The position wanted next. Every one before it is settled.
    uint64_t playing() const { return cursor_.playing(); }

private:
    PlayoutCursor cursor_;
    RateMatcher rate_;
    std::chrono::nanoseconds packetTime_;
};

}  // namespace RTP
}  // namespace AES67
