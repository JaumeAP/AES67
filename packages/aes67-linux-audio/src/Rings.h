//
// Rings.h
// AES67 Linux audio
//
// The rings between a card's thread and the network's: what RTPReceiver fills
// and RTPTransmitter empties, one for each channel.
//
#pragma once

#include "NetworkEngine/StreamChannelMapper.h"
#include "Shared/RingBuffer.hpp"

#include <array>
#include <cstddef>
#include <memory>
#include <vector>

namespace AES67::LinuxAudio {

using Rings = std::array<SPSCRingBuffer<float>, StreamChannelMapper::kMaxDeviceChannels>;

/// RingGuard lets a ring fill to this only while it does not know yet how much
/// the card reads at a time. After that RingGuard::roomFor() is the limit, which
/// for the streams PlaybackStream takes is never more than this.
inline constexpr size_t kRingFrames = 16384;

std::unique_ptr<Rings> makeRings();

/// Empties these rings, which outlive the streams that use them: what the last
/// one left behind would keep the channels of the next apart. While nobody
/// writes to them or reads them, so before a stream is given to anybody and
/// after the last one has been taken from everybody.
void emptyRings(Rings& rings, const std::vector<size_t>& channels);

/// The frames that every one of these rings has.
size_t leastWaiting(const Rings& rings, const std::vector<size_t>& channels);

}  // namespace AES67::LinuxAudio
