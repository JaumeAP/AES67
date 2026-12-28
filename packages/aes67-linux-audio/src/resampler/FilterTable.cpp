#include "FilterTable.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>

namespace AES67::LinuxAudio {
namespace {

constexpr size_t kTapsAtEqualRates = 96;
constexpr double kAttenuationDb = 120.0;

/// The modified Bessel function of the first kind and order 0, by its series.
double besselI0(double x) {
    double sum = 1.0;
    double term = 1.0;
    for (int k = 1; term > sum * 1e-17; ++k) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

double sinc(double x) {
    if (std::abs(x) < 1e-12) return 1.0;
    return std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
}

size_t tapsFor(double inPerOut) {
    const double wanted = static_cast<double>(kTapsAtEqualRates) * std::max(1.0, inPerOut);
    return (static_cast<size_t>(std::ceil(wanted)) + 7) / 8 * 8;
}

}  // namespace

std::shared_ptr<const FilterTable> FilterTable::forRatio(double inPerOut) {
    static std::mutex mutex;
    static std::map<double, std::weak_ptr<const FilterTable>> known;
    const std::lock_guard<std::mutex> lock(mutex);
    if (auto table = known[inPerOut].lock()) return table;
    auto table = std::make_shared<const FilterTable>(inPerOut);
    known[inPerOut] = table;
    return table;
}

FilterTable::FilterTable(double inPerOut)
    : taps_(tapsFor(inPerOut)), rows_((kPhases + 1) * taps_) {
    // Kaiser's two formulas: the window's shape for the attenuation, and the
    // width of the transition for that and the length.
    const double beta = 0.1102 * (kAttenuationDb - 8.7);
    const double transition = (kAttenuationDb - 8.0) /
                              (2.285 * 2.0 * std::numbers::pi * static_cast<double>(taps_ - 1));
    const double closed = 0.5 / std::max(1.0, inPerOut);  // in cycles per input sample
    const double cutoff = closed - transition / 2.0;
    const double half = static_cast<double>(taps_) / 2.0;
    const double windowScale = 1.0 / besselI0(beta);

    std::vector<double> row(taps_);
    for (size_t phase = 0; phase <= kPhases; ++phase) {
        const double fraction = static_cast<double>(phase) / kPhases;
        double sum = 0.0;
        for (size_t tap = 0; tap < taps_; ++tap) {
            const double distance = static_cast<double>(tap) - (half - 1.0) - fraction;
            const double inWindow = distance / half;
            const double window =
                besselI0(beta * std::sqrt(std::max(0.0, 1.0 - inWindow * inWindow))) * windowScale;
            row[tap] = 2.0 * cutoff * sinc(2.0 * cutoff * distance) * window;
            sum += row[tap];
        }
        // Each phase on its own at unity for a constant input: otherwise the
        // level would ripple with the position between two samples.
        for (size_t tap = 0; tap < taps_; ++tap) {
            rows_[phase * taps_ + tap] = static_cast<float>(row[tap] / sum);
        }
    }
}

void FilterTable::coefficientsAt(double fraction, float* out) const {
    const double place = fraction * static_cast<double>(kPhases);
    const size_t phase = std::min(static_cast<size_t>(place), kPhases - 1);
    const auto between = static_cast<float>(place - static_cast<double>(phase));
    const float* below = &rows_[phase * taps_];
    const float* above = below + taps_;
    for (size_t tap = 0; tap < taps_; ++tap) {
        out[tap] = below[tap] + between * (above[tap] - below[tap]);
    }
}

}  // namespace AES67::LinuxAudio
