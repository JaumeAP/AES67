//
// Sine.h
// AES67 Linux audio, tests
//
// A sine, and what is left of a signal when the best-fitting sine is taken out
// of it: total harmonic distortion plus noise, over the whole band.
//
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <utility>
#include <vector>

namespace AES67::LinuxAudio::Test {

inline float sineAt(double frequency, double rate, double frame, double level = 0.5) {
    return static_cast<float>(level *
                              std::sin(2.0 * std::numbers::pi * frequency * frame / rate));
}

struct SineFit {
    double level;      ///< of the sine, in the middle
    double residual;   ///< everything else against it, in dB
    double frequency;  ///< the one found
};

/// Least squares of a sine, a cosine and a constant, and of the first two
/// growing with time, which say how far beside `frequency` the sine is.
inline SineFit fitSineNear(const std::vector<float>& signal, double frequency, double rate) {
    constexpr size_t kTerms = 5;
    const double step = 2.0 * std::numbers::pi * frequency / rate;
    const double middle = static_cast<double>(signal.size()) / 2.0;
    const auto basisAt = [&](size_t i) {
        const double fromMiddle = static_cast<double>(i) - middle;
        const double place = step * fromMiddle;
        const double time = fromMiddle / middle;
        return std::array<double, kTerms>{std::sin(place), std::cos(place), 1.0,
                                          time * std::sin(place), time * std::cos(place)};
    };

    std::array<std::array<double, kTerms + 1>, kTerms> m{};
    for (size_t i = 0; i < signal.size(); ++i) {
        const auto basis = basisAt(i);
        for (size_t row = 0; row < kTerms; ++row) {
            for (size_t column = 0; column < kTerms; ++column) {
                m[row][column] += basis[row] * basis[column];
            }
            m[row][kTerms] += basis[row] * signal[i];
        }
    }
    for (size_t pivot = 0; pivot < kTerms; ++pivot) {
        for (size_t row = 0; row < kTerms; ++row) {
            if (row == pivot) continue;
            const double factor = m[row][pivot] / m[pivot][pivot];
            for (size_t column = 0; column <= kTerms; ++column) {
                m[row][column] -= factor * m[pivot][column];
            }
        }
    }
    std::array<double, kTerms> found{};
    for (size_t term = 0; term < kTerms; ++term) found[term] = m[term][kTerms] / m[term][term];

    double rest = 0.0;
    for (size_t i = 0; i < signal.size(); ++i) {
        const auto basis = basisAt(i);
        double off = signal[i];
        for (size_t term = 0; term < kTerms; ++term) off -= found[term] * basis[term];
        rest += off * off;
    }
    const double power = found[0] * found[0] + found[1] * found[1];
    const double turn = (found[0] * found[4] - found[1] * found[3]) / power / middle;
    return {std::sqrt(power),
            10.0 * std::log10(rest / static_cast<double>(signal.size()) / (power / 2.0)),
            frequency + turn * rate / (2.0 * std::numbers::pi)};
}

/// The sine near `frequency`. A resampler that follows a clock is entitled to
/// a frequency some ppm beside the one named: that is not distortion, so the
/// fit is made again where the last one found it.
inline SineFit fitSine(const std::vector<float>& signal, double frequency, double rate) {
    SineFit fit = fitSineNear(signal, frequency, rate);
    for (int again = 0; again < 2; ++again) {
        // Not a sine at all, or a broken one: what was found is no better.
        // Two loops at their limit and two cards 100 ppm off make 0.0022.
        if (!(std::abs(fit.frequency / frequency - 1.0) < 0.003)) break;
        fit = fitSineNear(signal, fit.frequency, rate);
    }
    return fit;
}

/// The worst tenth of a second of a longer signal: the largest residual, and
/// the level and the frequency furthest from what they should be.
inline SineFit worstTenth(const std::vector<float>& signal, double frequency, double rate,
                          double level = 0.5) {
    const auto window = static_cast<size_t>(rate / 10.0);
    SineFit worst{level, -1000.0, frequency};
    for (size_t start = 0; start + window <= signal.size(); start += window) {
        const auto from = signal.begin() + static_cast<std::ptrdiff_t>(start);
        const SineFit fit =
            fitSine({from, from + static_cast<std::ptrdiff_t>(window)}, frequency, rate);
        if (std::abs(fit.level - level) > std::abs(worst.level - level)) worst.level = fit.level;
        if (std::abs(fit.frequency - frequency) > std::abs(worst.frequency - frequency)) {
            worst.frequency = fit.frequency;
        }
        if (fit.residual > worst.residual) worst.residual = fit.residual;
    }
    return worst;
}

}  // namespace AES67::LinuxAudio::Test
