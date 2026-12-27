//
// Engines.h
// AES67 Linux audio
//
// The two directions of a card: everything received goes out through the one,
// and everything sent comes in through the other.
//
#pragma once

#include "AudioCard.h"
#include "CaptureStream.h"
#include "CardRunner.h"
#include "PlaybackStream.h"
#include "StreamSlots.h"

#include <memory>
#include <vector>

namespace AES67::LinuxAudio {

/// Adds and takes out streams while the card runs. The control thread's.
template <typename Card, typename Stream>
class Engine : public CardRunner {
public:
    /// False when no more fit.
    bool add(Stream& stream) {
        if (running()) stream.prepare(card_->format());
        return streams_.add(&stream);
    }

    /// When this returns, the stream may be destroyed.
    void remove(Stream& stream) { streams_.remove(&stream); }

protected:
    explicit Engine(std::unique_ptr<Card> card) : CardRunner(*card), card_(std::move(card)) {}

    void prepare(const CardFormat& format) override {
        interleaved_.assign(format.period * format.channels, 0.0F);
        streams_.forEach([&](Stream& stream) { stream.prepare(format); });
    }

    void restarted() override {
        streams_.pass([](Stream& stream) { stream.restart(); });
    }

    Card& card() { return *card_; }

    std::vector<float> interleaved_;
    StreamSlots<Stream> streams_;

private:
    std::unique_ptr<Card> card_;
};

class PlaybackEngine final : public Engine<PlaybackCard, PlaybackStream> {
public:
    explicit PlaybackEngine(std::unique_ptr<PlaybackCard> card) : Engine(std::move(card)) {}
    ~PlaybackEngine() override { stop(); }

private:
    void period() override;
};

class CaptureEngine final : public Engine<CaptureCard, CaptureStream> {
public:
    explicit CaptureEngine(std::unique_ptr<CaptureCard> card) : Engine(std::move(card)) {}
    ~CaptureEngine() override { stop(); }

private:
    void period() override;
};

}  // namespace AES67::LinuxAudio
