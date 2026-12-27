//
// PlaybackStream.h
// AES67 Linux audio
//
// One received stream on its way from its rings to the card. RTPReceiver fills
// the rings at the sender's clock; this reads them at the card's, through a
// resampler of its own, since each sender may follow another clock.
//
// The loop holds the sum of what waits in the ring and what waits in the
// card's buffer. The ring alone jumps by a period each time, and by more when
// this thread is late; the sum does not.
//
// On average the ring is left with one packet and 4 ms: the packet because
// they come whole, the 4 ms for a receiver's thread or a card that is late.
// When packets come later than that, the card's buffer covers for it too: the
// next period is only due when the last one is nearly played.
//
#pragma once

#include "AudioCard.h"
#include "RateLoop.h"
#include "Resampler.h"
#include "Rings.h"
#include "StreamMeter.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace AES67::LinuxAudio {

class PlaybackStream {
public:
    /// `channels` are the card's, and the rings' of the same number.
    PlaybackStream(Rings& rings, std::vector<size_t> channels, unsigned rate,
                   size_t packetFrames);

    /// Why this stream cannot be played on such a card: RingGuard, on the
    /// other side of the ring, lets no more than this wait there.
    static std::optional<std::string> whyNot(unsigned rate, size_t packetFrames,
                                             const CardFormat& card);

    /// For this card. Allocates; while the audio thread does not know the
    /// stream yet, or does not run.
    void prepare(const CardFormat& card);

    /// Playing, and without a period and a packet in its rings at the moment. While
    /// the card still has something to play it is worth waiting.
    bool wantsMore() const;

    /// One period into `interleaved`, on this stream's channels only.
    /// `queued` is what waits in the card's buffer before it.
    void render(float* interleaved, size_t queued);

    /// The card started again: what it held is gone.
    void restart();

    const StreamMeter& meter() const { return meter_; }

private:
    void stop();
    void discard(size_t frames);
    void readRings(size_t frames);

    Rings& rings_;
    std::vector<size_t> channels_;
    unsigned rate_;
    size_t packetFrames_;

    CardFormat card_;
    double inPerOut_{1.0};
    size_t mostExtra_{0};
    size_t block_{0};        ///< a period of the card's, in the stream's frames
    int settlePeriods_{1};
    int periodsOver_{0};     ///< in a row with too much waiting
    int periodsCalm_{0};     ///< in a row ready to start
    std::optional<Resampler> resampler_;
    std::optional<RateLoop> loop_;
    std::vector<std::vector<float>> in_;
    std::vector<std::vector<float>> out_;
    std::vector<const float*> inPointers_;
    std::vector<float*> outPointers_;
    bool running_{false};
    StreamMeter meter_;
};

}  // namespace AES67::LinuxAudio
