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
    double level;     ///< of the sine, in the middle
    double residual;  ///< everything else against it, in dB
};

/// Least squares of a sine, a cosine and a constant, and of the first two
/// growing with time. Those stand for a frequency a few ppm beside the one
/// named, which a resampler's loop is entitled to and which is not distortion.
inline SineFit fitSine(const std::vector<float>& signal, double frequency, double rate) {
    constexpr size_t kTerms = 5;
    const double step = 2.0 * std::numbers::pi * frequency / rate;
    const double middle = static_cast<double>(signal.size()) / 2.0;
    const auto basisAt = [&](size_t i) {
        const double place = step * static_cast<double>(i);
        const double time = (static_cast<double>(i) - middle) / middle;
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

    double rest = 0.0;
    for (size_t i = 0; i < signal.size(); ++i) {
        const auto basis = basisAt(i);
        double off = signal[i];
        for (size_t term = 0; term < kTerms; ++term) {
            off -= m[term][kTerms] / m[term][term] * basis[term];
        }
        rest += off * off;
    }
    const double level = std::hypot(m[0][kTerms] / m[0][0], m[1][kTerms] / m[1][1]);
    return {level, 10.0 * std::log10(rest / static_cast<double>(signal.size()) /
                                     (level * level / 2.0))};
}

/// The worst tenth of a second of a longer signal: the largest residual, and
/// the level furthest from `level`.
inline SineFit worstTenth(const std::vector<float>& signal, double frequency, double rate,
                          double level = 0.5) {
    const auto window = static_cast<size_t>(rate / 10.0);
    SineFit worst{level, -1000.0};
    for (size_t start = 0; start + window <= signal.size(); start += window) {
        const auto from = signal.begin() + static_cast<std::ptrdiff_t>(start);
        const SineFit fit =
            fitSine({from, from + static_cast<std::ptrdiff_t>(window)}, frequency, rate);
        if (std::abs(fit.level - level) > std::abs(worst.level - level)) worst.level = fit.level;
        if (fit.residual > worst.residual) worst.residual = fit.residual;
    }
    return worst;
}

}  // namespace AES67::LinuxAudio::Test
