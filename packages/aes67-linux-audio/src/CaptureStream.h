//
// CaptureStream.h
// AES67 Linux audio
//
// One stream to be sent, on its way from the card to its rings. The card fills
// them at its clock, through a resampler of the stream's own, and
// RTPTransmitter empties them at the network's, a packet at a time.
//
// The transmitter does not stop when a ring runs dry: it reads what there is
// from each, one after another, and sends silence for the rest. Rings that were
// filled in the middle of that are a packet apart from then on, which is a
// stream whose left and right no longer belong together. So after a dry ring
// nothing but silence goes in until all of them have twice been seen level.
//
#pragma once

#include "AudioCard.h"
#include "RateLoop.h"
#include "Resampler.h"
#include "Rings.h"
#include "StreamMeter.h"

#include <cstddef>
#include <optional>
#include <vector>

namespace AES67::LinuxAudio {

class CaptureStream {
public:
    /// Channel i of the stream is the card's `cardChannels[i]` and goes into
    /// ring `firstRing` + i, which is this stream's alone: two streams may
    /// send the same channel of the card.
    CaptureStream(Rings& rings, size_t firstRing, std::vector<size_t> cardChannels,
                  unsigned rate, size_t packetFrames);

    /// For this card. Allocates; while the audio thread does not know the
    /// stream yet, or does not run.
    void prepare(const CardFormat& card);

    /// One period out of the card. `waiting` is what the card held, these
    /// frames among them.
    void take(const float* interleaved, size_t waiting);

    /// The card started again: what it held is gone.
    void restart();

    const StreamMeter& meter() const { return meter_; }

private:
    void stop();
    void fillWithSilence(size_t level);

    /// Whether audio may go in: true once the rings are level again.
    bool aligned();

    Rings& rings_;
    std::vector<size_t> ringNumbers_;
    std::vector<size_t> cardChannels_;
    unsigned rate_;
    size_t packetFrames_;

    CardFormat card_;
    double outPerIn_{1.0};
    size_t before_{0};     ///< frames in the ring before a write, on average
    size_t mostExtra_{0};
    int settlePeriods_{1};
    int periodsOver_{0};   ///< in a row with too much waiting
    std::optional<Resampler> resampler_;
    std::optional<RateLoop> loop_;
    std::vector<std::vector<float>> in_;
    std::vector<std::vector<float>> out_;
    std::vector<const float*> inPointers_;
    std::vector<float*> outPointers_;
    std::vector<float> silence_;
    bool running_{false};
    int timesLevel_{0};
    StreamMeter meter_;
};

}  // namespace AES67::LinuxAudio
