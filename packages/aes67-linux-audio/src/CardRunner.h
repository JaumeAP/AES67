//
// CardRunner.h
// AES67 Linux audio
//
// Keeps one card going: opens it, runs the audio thread on it, and opens it
// again every two seconds when it could not be opened or went away. The two
// directions differ in what they do with a period.
//
// The audio thread lives as long as the card is open. Everything else here is
// the control thread's.
//
#pragma once

#include "AudioCard.h"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>

namespace AES67::LinuxAudio {

struct CardStatus {
    bool running{false};
    CardFormat format;   ///< of the last time it was open
    uint64_t xruns{0};
    std::string error;   ///< why it is not running, or was not
};

class CardRunner {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds kRetryEvery{2};

    virtual ~CardRunner() = default;
    CardRunner(const CardRunner&) = delete;
    CardRunner& operator=(const CardRunner&) = delete;

    /// Opens the card if it is time to, and closes it if it is gone.
    void tick(Clock::time_point now);

    void stop();

    bool running() const { return thread_.joinable(); }
    CardStatus status() const;

protected:
    explicit CardRunner(AudioCard& card) : card_(card) {}

    /// The streams get ready for this card. No audio thread yet.
    virtual void prepare(const CardFormat& format) = 0;

    /// The audio thread: one period, which the card is ready for.
    virtual void period() = 0;

    /// The audio thread: the card started again.
    virtual void restarted() = 0;

private:
    void run();

    /// Why the audio thread ended, or that it has not.
    enum class State { Running, Failed, Stuck };

    AudioCard& card_;
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::atomic<State> state_{State::Running};
    std::atomic<uint64_t> xruns_{0};
    Clock::time_point nextTry_{};
    CardFormat format_;
    std::string error_;
};

}  // namespace AES67::LinuxAudio
