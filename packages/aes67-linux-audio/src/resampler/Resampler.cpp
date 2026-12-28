#include "Resampler.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstring>

namespace AES67::LinuxAudio {
namespace {

/// Eight sums side by side, which is what lets the compiler use the vector
/// unit: added up in one, they have an order it may not change. In doubles, as
/// the rounding of floats would be louder than the last bit of 24.
float dot(const double* a, const float* b, size_t count) {
    std::array<double, 8> sums{};
    for (size_t i = 0; i < count; i += 8) {
        for (size_t lane = 0; lane < 8; ++lane) {
            sums[lane] += a[i + lane] * static_cast<double>(b[i + lane]);
        }
    }
    return static_cast<float>(((sums[0] + sums[1]) + (sums[2] + sums[3])) +
                              ((sums[4] + sums[5]) + (sums[6] + sums[7])));
}

}  // namespace

Resampler::Resampler(double inPerOut, size_t channels, size_t maxInput)
    : nominal_(inPerOut),
      step_(inPerOut),
      table_(FilterTable::forRatio(inPerOut)),
      // What is left over between two calls is less than one filter length
      // and one step.
      history_(channels, std::vector<float>(2 * table_->taps() + maxInput)),
      coefficients_(table_->taps()),
      held_(table_->taps() - 1) {}

void Resampler::reset() {
    for (auto& channel : history_) std::fill(channel.begin(), channel.end(), 0.0F);
    held_ = table_->taps() - 1;
    position_ = 0.0;
}

size_t Resampler::inputFor(size_t outFrames) const {
    if (outFrames == 0) return 0;
    const size_t needed =
        static_cast<size_t>(std::floor(positionOf(outFrames - 1))) + table_->taps();
    return needed > held_ ? needed - held_ : 0;
}

size_t Resampler::outputFor(size_t inFrames) const {
    // The last frame's first tap may be anywhere before this. One too many to
    // start from, and then the exact answer is inputFor's.
    const double end = static_cast<double>(held_ + inFrames + 1) -
                       static_cast<double>(table_->taps()) - position_;
    auto frames = static_cast<size_t>(std::max(0.0, std::ceil(end / step_) + 1.0));
    while (frames > 0 && inputFor(frames) > inFrames) --frames;
    return frames;
}

void Resampler::process(const float* const* in, size_t inFrames, float* const* out,
                        size_t outFrames) {
    assert(inFrames >= inputFor(outFrames));
    for (size_t channel = 0; channel < history_.size(); ++channel) {
        assert(held_ + inFrames <= history_[channel].size());
        std::memcpy(history_[channel].data() + held_, in[channel], inFrames * sizeof(float));
    }
    held_ += inFrames;

    const size_t taps = table_->taps();
    for (size_t frame = 0; frame < outFrames; ++frame) {
        const double place = positionOf(frame);
        const double whole = std::floor(place);
        const auto first = static_cast<size_t>(whole);
        table_->coefficientsAt(place - whole, coefficients_.data());
        for (size_t channel = 0; channel < history_.size(); ++channel) {
            out[channel][frame] = dot(coefficients_.data(), history_[channel].data() + first, taps);
        }
    }

    position_ = positionOf(outFrames);
    const size_t used = std::min(static_cast<size_t>(std::floor(position_)), held_);
    for (auto& channel : history_) {
        std::memmove(channel.data(), channel.data() + used, (held_ - used) * sizeof(float));
    }
    held_ -= used;
    position_ -= static_cast<double>(used);
}

}  // namespace AES67::LinuxAudio
