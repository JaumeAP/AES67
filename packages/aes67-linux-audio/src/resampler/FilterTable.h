//
// FilterTable.h
// AES67 Linux audio
//
// The low-pass filter the resampler reads a signal between its samples with: a
// sinc under a Kaiser window, worked out at 1024 places between two samples.
//
// Figures for equal rates, by Kaiser's formulas: 96 taps and 120 dB of
// attenuation give a transition of 0.082 of the sampling rate, which is put
// below half of it. At 48 kHz that is flat to 20 kHz and closed at 24 kHz.
// Between two of the 1024 places the coefficients are interpolated linearly,
// and what that is off by, (2 pi f / fs)^2 / (8 * 1024^2), stays under
// -121 dB up to 20 kHz.
//
// Large, slow to work out and never changed afterwards, so streams share it.
//
#pragma once

#include <cstddef>
#include <memory>
#include <vector>

namespace AES67::LinuxAudio {

class FilterTable {
public:
    static constexpr size_t kPhases = 1024;

    /// For reading `inPerOut` samples of the input for each one of the output.
    /// Above 1 the filter closes at half the OUTPUT's rate and is as much
    /// longer. The same table for the same ratio.
    static std::shared_ptr<const FilterTable> forRatio(double inPerOut);

    explicit FilterTable(double inPerOut);

    /// Always a multiple of 8.
    size_t taps() const { return taps_; }

    /// The coefficients for reading `fraction` (0 to 1) of a sample after tap
    /// taps() / 2 - 1.
    void coefficientsAt(double fraction, float* out) const;

private:
    size_t taps_;
    std::vector<float> rows_;  ///< kPhases + 1 rows of taps_
};

}  // namespace AES67::LinuxAudio
