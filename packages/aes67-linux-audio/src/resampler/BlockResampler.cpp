#include "BlockResampler.h"

#include <algorithm>
#include <cassert>
#include <cmath>

namespace AES67::LinuxAudio {
namespace {

/// The stream's side of a period that is `nominal` frames there. The correction
/// and the rounding add a few; twice as many and a little is well clear of it.
size_t roomFor(double nominal) { return 2 * static_cast<size_t>(std::ceil(nominal)) + 32; }

}  // namespace

BlockResampler BlockResampler::toCard(size_t period, double inPerOut, size_t channels) {
    return {inPerOut, channels, roomFor(static_cast<double>(period) * inPerOut), period};
}

BlockResampler BlockResampler::fromCard(size_t period, double inPerOut, size_t channels) {
    return {inPerOut, channels, period, roomFor(static_cast<double>(period) / inPerOut)};
}

BlockResampler::BlockResampler(double inPerOut, size_t channels, size_t mostIn, size_t mostOut)
    : resampler_(inPerOut, channels, mostIn),
      in_(channels, std::vector<float>(mostIn)),
      out_(channels, std::vector<float>(mostOut)) {
    // They stay good when this is moved: a vector's storage moves with it.
    for (auto& channel : in_) inPointers_.push_back(channel.data());
    for (auto& channel : out_) outPointers_.push_back(channel.data());
}

size_t BlockResampler::outputFor(size_t inFrames) const {
    return std::min(resampler_.outputFor(inFrames), mostOut());
}

void BlockResampler::process(size_t inFrames, size_t outFrames) {
    assert(inFrames <= mostIn() && outFrames <= mostOut());
    resampler_.process(inPointers_.data(), inFrames, outPointers_.data(), outFrames);
}

}  // namespace AES67::LinuxAudio
