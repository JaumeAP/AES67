//
// FakeParts.h
// AES67 Linux audio, tests
//
// A card and a clock for a machine that has neither. The card keeps time by
// the host's steady clock, plays into memory and captures sines: 1000 Hz on its
// first channel, 1100 on the second and so on. A test holds a FakeDevice and
// can take the card away.
//
#pragma once

#include "AudioCard.h"
#include "Sine.h"
#include "StreamClock.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace AES67::LinuxAudio::Test {

inline double toneOf(size_t channel) { return 1000.0 + 100.0 * static_cast<double>(channel); }

struct FakeDevice {
    std::atomic<bool> present{true};
    std::atomic<int> opened{0};
    std::atomic<size_t> period{0};        ///< what the card makes of any period asked for
    std::vector<float> played;            ///< interleaved, as far as playedSamples
    std::atomic<size_t> playedSamples{0};

    /// The last `frames` frames that were played on a channel.
    std::vector<float> lastPlayed(size_t channel, size_t channels, size_t frames) const {
        return playedUntil(playedSamples.load() / channels, channel, channels, frames);
    }

    /// The `frames` frames before the frame `end`, which was played already:
    /// for two channels of the same moment, as the card goes on playing.
    std::vector<float> playedUntil(size_t end, size_t channel, size_t channels,
                                   size_t frames) const {
        std::vector<float> signal;
        for (size_t frame = end - std::min(end, frames); frame < end; ++frame) {
            signal.push_back(played[frame * channels + channel]);
        }
        return signal;
    }
};

/// Both directions: what the host's clock says has gone through.
template <typename Card>
class FakeCard : public Card {
public:
    FakeCard(const CardSettings& settings, std::shared_ptr<FakeDevice> device)
        : device_(std::move(device)),
          format_{settings.rate, settings.channels, SampleFormat::S32, settings.period,
                  settings.bufferFor(settings.period)} {}

    bool open(std::string& error) override {
        if (!device_->present.load()) {
            error = "no such card";
            return false;
        }
        device_->opened.fetch_add(1);
        if (const size_t rounded = device_->period.load(); rounded != 0) {
            format_.buffer = format_.buffer / format_.period * rounded;
            format_.period = rounded;
        }
        begin();
        return true;
    }
    void close() override {}
    const CardFormat& format() const override { return format_; }
    std::string lastError() const override { return "the card is gone"; }

    CardWait wait(int timeoutMs) override {
        const auto until = Clock::now() + std::chrono::milliseconds(timeoutMs);
        while (true) {
            if (!device_->present.load()) return CardWait::Lost;
            if (gone() > static_cast<long>(format_.buffer)) {
                begin();
                return CardWait::Restarted;
            }
            if (gone() >= static_cast<long>(format_.period)) return CardWait::Ready;
            if (Clock::now() >= until) return CardWait::Timeout;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

protected:
    using Clock = std::chrono::steady_clock;

    void begin() {
        started_ = Clock::now();
        moved_ = 0;
    }

    /// Frames the card has moved and the program has not.
    long gone() const {
        const std::chrono::duration<double> since = Clock::now() - started_;
        return static_cast<long>(since.count() * format_.rate) - moved_;
    }

    std::shared_ptr<FakeDevice> device_;
    CardFormat format_;
    Clock::time_point started_;
    long moved_{0};
};

class FakePlayback final : public FakeCard<PlaybackCard> {
public:
    using FakeCard::FakeCard;

    size_t waiting() override {
        const long free = std::clamp(gone(), 0L, static_cast<long>(format_.buffer));
        return format_.buffer - static_cast<size_t>(free);
    }

    bool write(const float* interleaved) override {
        moved_ += static_cast<long>(format_.period);
        const size_t samples = format_.period * format_.channels;
        const size_t at = device_->playedSamples.load();
        if (at + samples <= device_->played.size()) {
            std::copy_n(interleaved, samples,
                        device_->played.begin() + static_cast<std::ptrdiff_t>(at));
            device_->playedSamples.store(at + samples);
        }
        return true;
    }
};

class FakeCapture final : public FakeCard<CaptureCard> {
public:
    using FakeCard::FakeCard;

    size_t waiting() override {
        return static_cast<size_t>(std::clamp(gone(), 0L, static_cast<long>(format_.buffer)));
    }

    bool read(float* interleaved) override {
        for (size_t i = 0; i < format_.period; ++i, ++position_) {
            for (size_t c = 0; c < format_.channels; ++c) {
                interleaved[i * format_.channels + c] =
                    sineAt(toneOf(c), format_.rate, static_cast<double>(position_));
            }
        }
        moved_ += static_cast<long>(format_.period);
        return true;
    }

private:
    size_t position_{0};
};

/// Locked, or whatever the test says.
class FakeClock final : public StreamClock {
public:
    explicit FakeClock(ClockStatus status) : status_(std::move(status)) {}

    void tick() override {}
    ClockStatus status() const override {
        const std::lock_guard<std::mutex> lock(mutex_);
        return status_;
    }
    Reference reference() override {
        return [this]() -> std::optional<uint64_t> {
            if (status().state != ClockState::Locked || inDoubt) return std::nullopt;
            return static_cast<uint64_t>(systemNanoseconds());
        };
    }
    void become(ClockStatus status) {
        const std::lock_guard<std::mutex> lock(mutex_);
        status_ = std::move(status);
    }

    std::atomic<bool> inDoubt{false};  ///< locked, and no time to give

private:
    mutable std::mutex mutex_;
    ClockStatus status_;
};

/// Whether `done` comes true within `seconds`, calling `between` meanwhile.
template <typename Between, typename Done>
bool within(double seconds, Between&& between, Done&& done) {
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    while (std::chrono::steady_clock::now() < until) {
        between();
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

}  // namespace AES67::LinuxAudio::Test
