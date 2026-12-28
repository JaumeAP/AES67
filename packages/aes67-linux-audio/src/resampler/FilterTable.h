//
// FilterTable.h
// AES67 Linux audio
//
// The low-pass filter the resampler reads a signal between its samples with: a
// sinc under a Kaiser window, worked out at 256 places between two samples.
//
// Figures for equal rates, by Kaiser's formulas: 128 taps and 150 dB of
// attenuation give a transition of 0.078 of the sampling rate, which is put
// below half of it. At 48 kHz that is flat to 20 kHz and closed at 24 kHz.
// Between the places the coefficients are interpolated by a cubic through four
// of them, and what that is off by, 3 / 128 * (2 pi f / fs / 256)^4, stays
// under -190 dB up to 20 kHz. So what is left is the 24 bits of the samples,
// and the coefficients are doubles, because floats would add as much again.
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
    static constexpr size_t kPhases = 256;

    /// For reading `inPerOut` samples of the input for each one of the output.
    /// Above 1 the filter closes at half the OUTPUT's rate and is as much
    /// longer. The same table for the same ratio.
    static std::shared_ptr<const FilterTable> forRatio(double inPerOut);

    explicit FilterTable(double inPerOut);

    /// Always a multiple of 8.
    size_t taps() const { return taps_; }

    /// The coefficients for reading `fraction` (0 to 1) of a sample after tap
    /// taps() / 2 - 1.
    void coefficientsAt(double fraction, double* out) const;

private:
    size_t taps_;
    std::vector<double> rows_;  ///< kPhases + 3 rows of taps_, from the place before 0
};

}  // namespace AES67::LinuxAudio
