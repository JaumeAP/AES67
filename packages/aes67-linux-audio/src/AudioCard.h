//
// AudioCard.h
// AES67 Linux audio
//
// A sound card as the rest of the program sees it. AlsaCard is the real one;
// the tests bring their own, which is how everything but AlsaCard is tested on
// a machine without a card, or without ALSA.
//
// One card, one direction. open() and close() are the control thread's; the
// rest belongs to the audio thread for as long as it runs, and does not
// allocate, lock or block beyond the timeout it is given.
//
#pragma once

#include "SampleFormat.h"

#include <cstddef>
#include <optional>
#include <string>

namespace AES67::LinuxAudio {

/// What the configuration asks for.
struct CardSettings {
    /// What "period" may be.
    static constexpr unsigned kLeastPeriod = 16;
    static constexpr unsigned kMostPeriod = 4096;

    std::string device{"default"};
    unsigned rate{48000};
    unsigned channels{2};
    std::optional<SampleFormat> format;  ///< the best one it has, when empty
    unsigned period{256};
    unsigned buffer{0};                  ///< three periods, when 0

    /// The buffer to ask for on a card that gave this period.
    size_t bufferFor(size_t realPeriod) const { return buffer != 0 ? buffer : 3 * realPeriod; }

    bool operator==(const CardSettings&) const = default;
};

/// What the card gave.
struct CardFormat {
    unsigned rate{0};
    unsigned channels{0};
    SampleFormat sample{SampleFormat::S32};
    size_t period{0};
    size_t buffer{0};
};

enum class CardWait {
    Ready,      ///< a period can be transferred
    Timeout,
    Restarted,  ///< it ran over or dry, or was suspended, and goes on
    Lost        ///< it will not go on; lastError() says why
};

class AudioCard {
public:
    virtual ~AudioCard() = default;

    virtual bool open(std::string& error) = 0;
    virtual void close() = 0;
    virtual const CardFormat& format() const = 0;

    virtual CardWait wait(int timeoutMs) = 0;

    /// Frames in the card's buffer: written and not played yet, or captured
    /// and not read yet. Never more than the buffer holds.
    virtual size_t waiting() = 0;

    virtual std::string lastError() const = 0;
};

class PlaybackCard : public AudioCard {
public:
    /// One period, interleaved. False when the card did not take it; wait()
    /// then says what became of the card.
    virtual bool write(const float* interleaved) = 0;
};

class CaptureCard : public AudioCard {
public:
    /// One period, interleaved. False when there was none after all.
    virtual bool read(float* interleaved) = 0;
};

}  // namespace AES67::LinuxAudio
