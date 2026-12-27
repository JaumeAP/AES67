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

/// RingGuard lets a ring fill to this only while it does not know yet how much
/// the card reads at a time. After that RingGuard::roomFor() is the limit, which
/// for the streams PlaybackStream takes is never more than this.
inline constexpr size_t kRingFrames = 16384;

std::unique_ptr<Rings> makeRings(size_t frames = kRingFrames);

/// The frames that every one of these rings has.
size_t leastWaiting(const Rings& rings, const std::vector<size_t>& channels);

}  // namespace AES67::LinuxAudio
