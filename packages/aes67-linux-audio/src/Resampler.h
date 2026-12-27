//
// Resampler.h
// AES67 Linux audio
//
// Takes the samples of one clock and gives those of another. The two rates may
// be nominally the same and differ by their crystals, or be 48 and 96 kHz; the
// ratio is a number that is moved a little at any time.
//
// It allocates in its constructor and never again. One thread uses it.
//
#pragma once

#include "FilterTable.h"

#include <cstddef>
#include <memory>
#include <vector>

namespace AES67::LinuxAudio {

class Resampler {
public:
    /// `inPerOut` is the input's nominal rate over the output's. `maxInput` is
    /// the most frames one process() is given.
    Resampler(double inPerOut, size_t channels, size_t maxInput);

    /// Reads the input faster by this part of itself: 1e-6 is one ppm.
    void setCorrection(double correction) { step_ = nominal_ * (1.0 + correction); }

    /// Exactly how many input frames `outFrames` of output take now.
    size_t inputFor(size_t outFrames) const;

    /// The most output frames that `inFrames` of input are enough for now.
    size_t outputFor(size_t inFrames) const;

    /// Takes `inFrames` and gives `outFrames`, one array per channel. The two
    /// have to go together: `inFrames` is at least inputFor(outFrames).
    void process(const float* const* in, size_t inFrames, float* const* out, size_t outFrames);

    /// Forgets the signal, as if silence had gone before.
    void reset();

    /// How long the filter holds a sample back, in input frames.
    double delay() const { return static_cast<double>(table_->taps()) / 2.0; }

    size_t channels() const { return history_.size(); }

private:
    double positionOf(size_t outFrame) const {
        return position_ + static_cast<double>(outFrame) * step_;
    }

    double nominal_;
    double step_;
    std::shared_ptr<const FilterTable> table_;
    std::vector<std::vector<float>> history_;  ///< per channel, `held_` frames in use
    std::vector<float> coefficients_;
    size_t held_;
    double position_{0.0};  ///< of the next output frame's first tap, in history_
};

}  // namespace AES67::LinuxAudio
