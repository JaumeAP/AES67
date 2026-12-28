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
        : cursor_(cushion, capacity),
          rate_(cushion),
          cushion_(cushion),
          capacity_(capacity),
          packetTime_(packetTime) {}

    /// `newest` and `runStart` as PlayoutCursor::next() takes them.
    Turn next(uint64_t newest, uint64_t runStart) {
        Turn turn;
        const bool played = cursor_.playing() > 1;
        turn.step = cursor_.next(newest, runStart);
        // A turn that played nothing leaves the ring a packet short, whether
        // nothing was there or a new run's cushion was filling. When the
        // packets then come all at once, as after a machine stood still, that
        // many are played at once. Half a per cent faster would do the same in
        // ten seconds for 50 ms, and a reader that resamples for the difference
        // of two crystals can neither follow that nor tell it from a drift.
        // They may come in parts, so that the ring looks right in between; what
        // has not come after kLate is not taken for late any more.
        if (played && turn.step.action != PlayoutCursor::Action::Play) {
            owed_ = std::min(owed_ + 1, capacity_);
            sinceEmpty_ = std::chrono::nanoseconds(0);
        } else if (owed_ > 0 && turn.step.waiting > cushion_) {
            --owed_;
            return turn;  // the next turn is due when this one was
        } else if (owed_ > 0) {
            sinceEmpty_ += packetTime_;
            if (sinceEmpty_ >= kLate) owed_ = 0;
        }
        // A cushion that is still filling says nothing about the rate.
        if (turn.step.action != PlayoutCursor::Action::Wait) rate_.observe(turn.step.waiting);
        turn.untilNext = std::chrono::nanoseconds(static_cast<int64_t>(
            static_cast<double>(packetTime_.count()) * (1.0 + rate_.adjustment())));
        return turn;
    }

    /// The position wanted next. Every one before it is settled.
    uint64_t playing() const { return cursor_.playing(); }

private:
    /// How long after a turn that played nothing its packet may still come.
    static constexpr std::chrono::milliseconds kLate{100};

    PlayoutCursor cursor_;
    RateMatcher rate_;
    uint64_t cushion_;
    uint64_t capacity_;
    uint64_t owed_{0};  ///< turns that played nothing and were not made up for
    std::chrono::nanoseconds sinceEmpty_{0};  ///< since the last of them
    std::chrono::nanoseconds packetTime_;
};

}  // namespace RTP
}  // namespace AES67
