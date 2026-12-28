//
// BlockResampler.h
// AES67 Linux audio
//
// A Resampler with the buffers in front of it and behind it. The card's side
// always takes or gives a whole period, and how many frames that makes on the
// stream's side changes a little each time. This is where the sizes of both
// come from, so that nobody else has to get them right.
//
#pragma once

#include "Resampler.h"

#include <cstddef>
#include <vector>

namespace AES67::LinuxAudio {

class BlockResampler {
public:
    /// Gives a card `period` frames each time.
    static BlockResampler toCard(size_t period, double inPerOut, size_t channels);

    /// Takes `period` frames from a card each time.
    static BlockResampler fromCard(size_t period, double inPerOut, size_t channels);

    size_t mostIn() const { return in_.front().size(); }
    size_t mostOut() const { return out_.front().size(); }

    float* in(size_t channel) { return in_[channel].data(); }
    const float* out(size_t channel) const { return out_[channel].data(); }

    void reset() { resampler_.reset(); }
    void setCorrection(double correction) { resampler_.setCorrection(correction); }
    size_t inputFor(size_t outFrames) const { return resampler_.inputFor(outFrames); }

    /// As Resampler's, and never more than fits.
    size_t outputFor(size_t inFrames) const;

    /// The first `inFrames` of in() become the first `outFrames` of out().
    void process(size_t inFrames, size_t outFrames);

private:
    BlockResampler(double inPerOut, size_t channels, size_t mostIn, size_t mostOut);

    Resampler resampler_;
    std::vector<std::vector<float>> in_;
    std::vector<std::vector<float>> out_;
    std::vector<const float*> inPointers_;
    std::vector<float*> outPointers_;
};

}  // namespace AES67::LinuxAudio
