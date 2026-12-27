#include "Rings.h"

#include <algorithm>
#include <tuple>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

template <size_t... Channel>
std::unique_ptr<Rings> makeRingsOf(size_t frames, std::index_sequence<Channel...>) {
    return std::unique_ptr<Rings>(
        new Rings{(static_cast<void>(Channel), SPSCRingBuffer<float>(frames))...});
}

}  // namespace

std::unique_ptr<Rings> makeRings(size_t frames) {
    return makeRingsOf(frames, std::make_index_sequence<std::tuple_size_v<Rings>>{});
}

void emptyRings(Rings& rings, const std::vector<size_t>& channels) {
    for (const size_t channel : channels) rings[channel].reset();
}

size_t leastWaiting(const Rings& rings, const std::vector<size_t>& channels) {
    size_t least = kRingFrames;
    for (const size_t channel : channels) least = std::min(least, rings[channel].available());
    return least;
}

}  // namespace AES67::LinuxAudio
