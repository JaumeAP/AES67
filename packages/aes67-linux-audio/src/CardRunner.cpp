#include "CardRunner.h"

#include "Driver/AudioThreadPriority.h"

namespace AES67::LinuxAudio {
namespace {

constexpr int kWaitMs = 100;

/// A card that moves nothing for this many waits is not coming back by itself.
constexpr int kStuckWaits = 10;

}  // namespace

void CardRunner::tick(Clock::time_point now) {
    if (thread_.joinable()) {
        const State state = state_.load();
        if (state == State::Running) return;
        thread_.join();
        error_ = state == State::Stuck ? "the card stopped: nothing moved for a second"
                                       : card_.lastError();
        card_.close();
        nextTry_ = now + kRetryEvery;
        return;
    }
    if (now < nextTry_) return;
    nextTry_ = now + kRetryEvery;
    std::string error;
    if (!card_.open(error)) {
        error_ = error;
        return;
    }
    error_.clear();
    format_ = card_.format();
    prepare(format_);
    stopping_.store(false);
    state_.store(State::Running);
    thread_ = std::thread([this] { run(); });
}

void CardRunner::stop() {
    stopping_.store(true);
    if (!thread_.joinable()) return;
    thread_.join();
    card_.close();
}

CardStatus CardRunner::status() const {
    return {running() && state_.load() == State::Running, format_, xruns_.load(), error_};
}

void CardRunner::run() {
    // Best effort: without the right to it the audio still goes, with less
    // to spare. The shared helper says so in the log.
    AudioThreadPriority::configureForRealTime(1000.0 * static_cast<double>(format_.period) /
                                              format_.rate);
    int idleWaits = 0;
    while (!stopping_.load(std::memory_order_relaxed)) {
        switch (card_.wait(kWaitMs)) {
            case CardWait::Ready:
                idleWaits = 0;
                period();
                break;
            case CardWait::Restarted:
                // Counted with the idle ones: a card that only ever restarts
                // is as stuck as one that does nothing.
                xruns_.fetch_add(1, std::memory_order_relaxed);
                ++idleWaits;
                restarted();
                break;
            case CardWait::Timeout:
                ++idleWaits;
                break;
            case CardWait::Lost:
                state_.store(State::Failed);
                return;
        }
        if (idleWaits >= kStuckWaits) {
            state_.store(State::Stuck);
            return;
        }
    }
}

}  // namespace AES67::LinuxAudio
