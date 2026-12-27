#include "AlsaCard.h"

#include <alsa/asoundlib.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <thread>
#include <utility>
#include <vector>

namespace AES67::LinuxAudio {
namespace {

/// With no format asked for, the one that loses least, and of those the one
/// that most cards have.
constexpr std::array kPreferred{SampleFormat::S32, SampleFormat::S24In3, SampleFormat::S24In4,
                                SampleFormat::Float, SampleFormat::S16};

snd_pcm_format_t alsaFormat(SampleFormat format) {
    switch (format) {
        case SampleFormat::S32: return SND_PCM_FORMAT_S32_LE;
        case SampleFormat::S24In3: return SND_PCM_FORMAT_S24_3LE;
        case SampleFormat::S24In4: return SND_PCM_FORMAT_S24_LE;
        case SampleFormat::Float: return SND_PCM_FORMAT_FLOAT_LE;
        case SampleFormat::S16: break;
    }
    return SND_PCM_FORMAT_S16_LE;
}

/// What both directions have in common, which is nearly all of it.
class AlsaPcm {
public:
    AlsaPcm(CardSettings settings, snd_pcm_stream_t direction)
        : settings_(std::move(settings)), direction_(direction) {}
    ~AlsaPcm() { close(); }
    AlsaPcm(const AlsaPcm&) = delete;
    AlsaPcm& operator=(const AlsaPcm&) = delete;

    bool open(std::string& error);
    void close();
    const CardFormat& format() const { return format_; }
    CardWait wait(int timeoutMs);
    size_t waiting();
    std::string lastError() const { return lastError_; }

    bool write(const float* interleaved);
    bool read(float* interleaved);

private:
    bool playing() const { return direction_ == SND_PCM_STREAM_PLAYBACK; }
    bool configure(std::string& error);
    bool chooseHardware(snd_pcm_hw_params_t* params, std::string& error);

    /// Prepares and starts, playback with a full buffer of silence in front.
    int begin();

    CardWait recover(int code);

    CardSettings settings_;
    snd_pcm_stream_t direction_;
    snd_pcm_t* pcm_{nullptr};
    CardFormat format_;
    std::vector<uint8_t> bytes_;
    int failed_{0};                ///< what a transfer returned, for wait()
    const char* lastError_{""};    ///< one of ALSA's own, which are never freed
};

std::string because(const std::string& what, int code) {
    return what + ": " + snd_strerror(code);
}

bool AlsaPcm::open(std::string& error) {
    close();
    // Not blocking, so that a card another program holds is an error now and
    // not a wait for as long as that program lives.
    const int code = snd_pcm_open(&pcm_, settings_.device.c_str(), direction_, SND_PCM_NONBLOCK);
    if (code < 0) {
        pcm_ = nullptr;
        error = because("cannot open \"" + settings_.device + "\"", code);
        return false;
    }
    if (!configure(error)) {
        error = "\"" + settings_.device + "\": " + error;
        close();
        return false;
    }
    failed_ = 0;
    bytes_.assign(format_.period * format_.channels * bytesPerSample(format_.sample), 0);
    if (const int started = begin(); started < 0) {
        error = because("cannot start \"" + settings_.device + "\"", started);
        close();
        return false;
    }
    return true;
}

void AlsaPcm::close() {
    if (pcm_ != nullptr) snd_pcm_close(pcm_);
    pcm_ = nullptr;
}

bool AlsaPcm::chooseHardware(snd_pcm_hw_params_t* params, std::string& error) {
    if (const int code = snd_pcm_hw_params_any(pcm_, params); code < 0) {
        error = because("it has no configuration", code);
        return false;
    }
    if (const int code =
            snd_pcm_hw_params_set_access(pcm_, params, SND_PCM_ACCESS_RW_INTERLEAVED);
        code < 0) {
        error = because("it takes no interleaved samples", code);
        return false;
    }

    const auto takes = [&](SampleFormat format) {
        return snd_pcm_hw_params_test_format(pcm_, params, alsaFormat(format)) == 0;
    };
    if (settings_.format) {
        format_.sample = *settings_.format;
        if (!takes(format_.sample)) {
            error = std::string("it does not take ") + formatName(format_.sample);
            return false;
        }
    } else {
        const auto* chosen = std::find_if(kPreferred.begin(), kPreferred.end(), takes);
        if (chosen == kPreferred.end()) {
            error = "it takes none of S32_LE, S24_3LE, S24_LE, FLOAT_LE and S16_LE";
            return false;
        }
        format_.sample = *chosen;
    }
    if (const int code = snd_pcm_hw_params_set_format(pcm_, params, alsaFormat(format_.sample));
        code < 0) {
        error = because("format", code);
        return false;
    }

    if (snd_pcm_hw_params_set_channels(pcm_, params, settings_.channels) < 0) {
        unsigned least = 0;
        unsigned most = 0;
        snd_pcm_hw_params_get_channels_min(params, &least);
        snd_pcm_hw_params_get_channels_max(params, &most);
        error = "it does not take " + std::to_string(settings_.channels) + " channels, but " +
                std::to_string(least) + " to " + std::to_string(most);
        return false;
    }
    format_.channels = settings_.channels;

    if (snd_pcm_hw_params_set_rate(pcm_, params, settings_.rate, 0) < 0) {
        unsigned least = 0;
        unsigned most = 0;
        snd_pcm_hw_params_get_rate_min(params, &least, nullptr);
        snd_pcm_hw_params_get_rate_max(params, &most, nullptr);
        error = "it does not take " + std::to_string(settings_.rate) + " Hz; between " +
                std::to_string(least) + " and " + std::to_string(most) + " it does";
        return false;
    }

    snd_pcm_uframes_t period = settings_.period;
    if (const int code = snd_pcm_hw_params_set_period_size_near(pcm_, params, &period, nullptr);
        code < 0) {
        error = because("period", code);
        return false;
    }
    snd_pcm_uframes_t buffer = settings_.buffer != 0 ? settings_.buffer : 3 * period;
    if (const int code = snd_pcm_hw_params_set_buffer_size_near(pcm_, params, &buffer);
        code < 0) {
        error = because("buffer", code);
        return false;
    }
    if (const int code = snd_pcm_hw_params(pcm_, params); code < 0) {
        error = because("it refused the configuration", code);
        return false;
    }

    // What was asked for and what was committed are two things: a driver may
    // take a value and round it.
    snd_pcm_hw_params_get_rate(params, &format_.rate, nullptr);
    snd_pcm_hw_params_get_period_size(params, &period, nullptr);
    snd_pcm_hw_params_get_buffer_size(params, &buffer);
    format_.period = period;
    format_.buffer = buffer;
    if (format_.rate != settings_.rate) {
        error = "asked for " + std::to_string(settings_.rate) + " Hz it runs at " +
                std::to_string(format_.rate);
        return false;
    }
    if (buffer < 2 * period) {
        error = "its buffer of " + std::to_string(buffer) + " frames holds less than two periods of " +
                std::to_string(period);
        return false;
    }
    return true;
}

bool AlsaPcm::configure(std::string& error) {
    snd_pcm_hw_params_t* hardware = nullptr;
    snd_pcm_hw_params_alloca(&hardware);
    if (!chooseHardware(hardware, error)) return false;

    snd_pcm_sw_params_t* software = nullptr;
    snd_pcm_sw_params_alloca(&software);
    snd_pcm_uframes_t boundary = 0;
    int code = snd_pcm_sw_params_current(pcm_, software);
    if (code >= 0) code = snd_pcm_sw_params_get_boundary(software, &boundary);
    if (code >= 0) code = snd_pcm_sw_params_set_avail_min(pcm_, software, format_.period);
    // Started by begin() and not by a write that happens to reach a level.
    if (code >= 0) code = snd_pcm_sw_params_set_start_threshold(pcm_, software, boundary);
    if (code >= 0) code = snd_pcm_sw_params(pcm_, software);
    if (code < 0) {
        error = because("it refused when to wake up", code);
        return false;
    }
    return true;
}

int AlsaPcm::begin() {
    if (const int code = snd_pcm_prepare(pcm_); code < 0) return code;
    if (playing()) {
        std::fill(bytes_.begin(), bytes_.end(), uint8_t{0});  // zero in every format
        size_t left = format_.buffer;
        while (left > 0) {
            const snd_pcm_sframes_t done =
                snd_pcm_writei(pcm_, bytes_.data(), std::min(left, format_.period));
            if (done == -EAGAIN) break;
            if (done < 0) return static_cast<int>(done);
            left -= static_cast<size_t>(done);
        }
    }
    return snd_pcm_start(pcm_);
}

CardWait AlsaPcm::recover(int code) {
    if (code == -ESTRPIPE) {
        // The machine slept. The card may still be asleep, and then this is
        // tried again; one that cannot go on where it was is started anew.
        if (snd_pcm_resume(pcm_) == -EAGAIN) {
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            failed_ = code;
            return CardWait::Timeout;
        }
        code = -EPIPE;
    }
    if (code == -EPIPE) code = begin();
    if (code < 0) {
        lastError_ = snd_strerror(code);
        return CardWait::Lost;
    }
    return CardWait::Restarted;
}

CardWait AlsaPcm::wait(int timeoutMs) {
    using Clock = std::chrono::steady_clock;
    if (failed_ < 0) return recover(std::exchange(failed_, 0));
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (true) {
        const snd_pcm_sframes_t available = snd_pcm_avail_update(pcm_);
        if (available < 0) return recover(static_cast<int>(available));
        if (static_cast<size_t>(available) >= format_.period) return CardWait::Ready;
        const auto left =
            std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now());
        // A plugin's descriptor may say ready when there is not a period yet,
        // so this goes round until there is or the time is over.
        if (left.count() <= 0) return CardWait::Timeout;
        const int code = snd_pcm_wait(pcm_, static_cast<int>(left.count()));
        if (code == 0) return CardWait::Timeout;
        if (code < 0 && code != -EINTR) return recover(code);
    }
}

size_t AlsaPcm::waiting() {
    // Asked of the hardware now, not as of the last interrupt.
    const snd_pcm_sframes_t available = snd_pcm_avail(pcm_);
    if (available < 0) return playing() ? 0 : format_.period;
    const size_t frames = std::min(static_cast<size_t>(available), format_.buffer);
    return playing() ? format_.buffer - frames : frames;
}

bool AlsaPcm::write(const float* interleaved) {
    encodeSamples(format_.sample, interleaved, format_.period * format_.channels, bytes_.data());
    const size_t frameBytes = format_.channels * bytesPerSample(format_.sample);
    size_t done = 0;
    while (done < format_.period) {
        const snd_pcm_sframes_t code =
            snd_pcm_writei(pcm_, bytes_.data() + done * frameBytes, format_.period - done);
        if (code == -EINTR) continue;
        if (code <= 0) {
            failed_ = code == 0 ? -EIO : static_cast<int>(code);
            // There was room for a period, wait() said so. A card that takes
            // it back has to start again.
            if (failed_ == -EAGAIN) failed_ = -EPIPE;
            return false;
        }
        done += static_cast<size_t>(code);
    }
    return true;
}

bool AlsaPcm::read(float* interleaved) {
    const size_t frameBytes = format_.channels * bytesPerSample(format_.sample);
    size_t done = 0;
    while (done < format_.period) {
        const snd_pcm_sframes_t code =
            snd_pcm_readi(pcm_, bytes_.data() + done * frameBytes, format_.period - done);
        if (code == -EINTR) continue;
        if (code <= 0) {
            failed_ = code == 0 ? -EIO : static_cast<int>(code);
            if (failed_ == -EAGAIN) failed_ = -EPIPE;
            return false;
        }
        done += static_cast<size_t>(code);
    }
    decodeSamples(format_.sample, bytes_.data(), format_.period * format_.channels, interleaved);
    return true;
}

/// The interface both ways, over the one AlsaPcm.
template <typename Card>
class AlsaCard : public Card {
public:
    AlsaCard(const CardSettings& settings, snd_pcm_stream_t direction)
        : pcm_(settings, direction) {}

    bool open(std::string& error) override { return pcm_.open(error); }
    void close() override { pcm_.close(); }
    const CardFormat& format() const override { return pcm_.format(); }
    CardWait wait(int timeoutMs) override { return pcm_.wait(timeoutMs); }
    size_t waiting() override { return pcm_.waiting(); }
    std::string lastError() const override { return pcm_.lastError(); }

protected:
    AlsaPcm pcm_;
};

class AlsaPlayback final : public AlsaCard<PlaybackCard> {
public:
    explicit AlsaPlayback(const CardSettings& settings)
        : AlsaCard(settings, SND_PCM_STREAM_PLAYBACK) {}
    bool write(const float* interleaved) override { return pcm_.write(interleaved); }
};

class AlsaCapture final : public AlsaCard<CaptureCard> {
public:
    explicit AlsaCapture(const CardSettings& settings)
        : AlsaCard(settings, SND_PCM_STREAM_CAPTURE) {}
    bool read(float* interleaved) override { return pcm_.read(interleaved); }
};

}  // namespace

std::unique_ptr<PlaybackCard> makeAlsaPlayback(const CardSettings& settings) {
    return std::make_unique<AlsaPlayback>(settings);
}

std::unique_ptr<CaptureCard> makeAlsaCapture(const CardSettings& settings) {
    return std::make_unique<AlsaCapture>(settings);
}

}  // namespace AES67::LinuxAudio
