//
// PCMPlayout.h
// AES67 macOS Driver
// What RTPReceiver does with one packet's audio once it has it: payload to
// interleaved float, interleaved float to the device rings. No sockets, no
// threads and no state, so it is tested on its own (TestPCMPlayout).
//
// Nothing here locks or allocates. PCMCodec's Apple decoders keep a per-thread
// scratch buffer that grows to the largest packet the thread has handled.
//
#pragma once

#include "NetworkEngine/RTP/PCMCodec.h"
#include "NetworkEngine/StreamChannelMapper.h"
#include "Shared/RingBuffer.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace AES67 {

/// Decodes a big-endian "L16" or "L24" payload into `audio`. Returns the whole
/// frames decoded; bytes past the last whole frame are left out. Zero, with
/// `audio` untouched, for another encoding, no channels, less than a frame,
/// more than kMaxFramesPerPacket of them or more samples than `audio` holds.
inline size_t decodePayload(const std::string& encoding, const uint8_t* payload,
                            size_t payloadSize, size_t channels, std::span<float> audio) {
    const bool isL16 = encoding == "L16";
    if ((!isL16 && encoding != "L24") || channels == 0) return 0;

    const size_t bytesPerSample = isL16 ? 2 : 3;
    const size_t frames = payloadSize / (bytesPerSample * channels);
    if (frames == 0 || frames > kMaxFramesPerPacket) return 0;
    if (frames * channels > audio.size()) return 0;

    // frames is derived from payloadSize, so the samples are all there.
    if (isL16) {
        decodeL16BE(payload, frames * channels, audio.data());
    } else {
        decodeL24BE(payload, frames * channels, audio.data());
    }
    return frames;
}

/// Writes a block of `channels` interleaved stream channels to the device
/// channels `routes` gives them. The routes are carriedRoutes() of the stream's
/// mapping and width: each names channels that exist, in stream-channel order.
/// A block of more than kMaxFramesPerPacket frames is left out.
inline void playToDevice(
    const float* interleavedAudio, size_t frames, size_t channels,
    const std::vector<ChannelRoute>& routes,
    std::array<SPSCRingBuffer<float>, StreamChannelMapper::kMaxDeviceChannels>& deviceChannels) {
    // The stack buffer below is sized by the same bound the decoder enforces.
    if (frames > kMaxFramesPerPacket) return;

    float channelBuffer[kMaxFramesPerPacket];
    size_t inBuffer = channels; // none yet

    for (const ChannelRoute& route : routes) {
        // Deinterleaved once, however many device channels this one feeds:
        // that is the expensive half, and each of them wants the same buffer.
        if (route.streamChannel != inBuffer) {
            inBuffer = route.streamChannel;
            deinterleaveChannel(interleavedAudio, channelBuffer, frames, channels, inBuffer);
        }
        deviceChannels[route.deviceChannel].write(channelBuffer, frames);
    }
}

} // namespace AES67
