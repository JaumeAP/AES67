//
// Rings.h
// AES67 Linux audio
//
// The rings between a card's thread and the network's: what RTPReceiver fills
// and RTPTransmitter empties, one for each channel.
//
#pragma once

#include "Shared/RingBuffer.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace AES67::LinuxAudio {

using Rings = std::array<SPSCRingBuffer<float>, 128>;

/// More than RingGuard ever lets a ring fill, so that the size of the ring
/// decides nothing.
inline constexpr size_t kRingFrames = 16384;

std::unique_ptr<Rings> makeRings(size_t frames = kRingFrames);

/// The frames that every one of these rings has.
size_t leastWaiting(const Rings& rings, const std::vector<size_t>& channels);

}  // namespace AES67::LinuxAudio
