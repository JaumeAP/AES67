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
#include <string>

namespace AES67 {

/// Frames one packet may carry, and the one bound every buffer here is sized
/// from. 512 frames is 10.6 ms at 48 kHz, an order of magnitude above the 1 ms
/// AES67 asks for, so a packet above it is malformed rather than merely large.
/// It used to be stated twice — 512 where a packet was decoded, 4096 where the
/// result was de-interleaved — which left the de-interleave buffer eight times
/// the size anything could reach and the two free to drift apart (2026-09-04
/// audit).
inline constexpr size_t kMaxFramesPerPacket = 512;

/// Decodes a big-endian "L16" or "L24" payload into `audio`, which must hold
/// kMaxFramesPerPacket * channels floats. Returns the whole frames decoded;
/// bytes past the last whole frame are left out. Zero, with `audio` untouched,
/// for another encoding, no channels, less than a frame or more than
/// kMaxFramesPerPacket of them.
inline size_t decodePayload(const std::string& encoding, const uint8_t* payload,
                            size_t payloadSize, size_t channels, float* audio) {
    const bool isL16 = encoding == "L16";
    if ((!isL16 && encoding != "L24") || channels == 0) return 0;

    const size_t bytesPerSample = isL16 ? 2 : 3;
    const size_t frames = payloadSize / (bytesPerSample * channels);
    if (frames == 0 || frames > kMaxFramesPerPacket) return 0;

    // frames is derived from payloadSize, so the samples are all there.
    if (isL16) {
        decodeL16BE(payload, frames * channels, audio);
    } else {
        decodeL24BE(payload, frames * channels, audio);
    }
    return frames;
}

/// Writes a block of `channels` interleaved stream channels to the device
/// channels `mapping` gives them.
///
/// `makeRoom(frames)` is asked once, after the block has been found writable
/// and before anything is written; false leaves the block out.
template <typename MakeRoom>
void playToDevice(const float* interleavedAudio, size_t frames, size_t channels,
                  const ChannelMapping& mapping,
                  std::array<SPSCRingBuffer<float>, 128>& deviceChannels,
                  MakeRoom&& makeRoom) {
    // Validate the block, when the block is what this takes. A routed mapping
    // is checked route by route below, because its channels are not a range.
    if (mapping.routes.empty()) {
        if (mapping.deviceChannelStart + channels > deviceChannels.size()) {
            return; // Mapping out of range
        }
    }

    // The stack buffer below is sized by the same bound the decoder enforces.
    if (frames > kMaxFramesPerPacket) {
        return;
    }

    if (!makeRoom(frames)) return;

    float channelBuffer[kMaxFramesPerPacket];

    // Write each stream channel to its mapped device channel
    // This de-interleaves: [ch0_f0, ch1_f0, ch0_f1, ch1_f1, ...]
    //                   → deviceChannels[0]: [ch0_f0, ch0_f1, ...]
    //                   → deviceChannels[1]: [ch1_f0, ch1_f1, ...]

    // The samples are passed rather than captured: what this writes has to
    // have been deinterleaved first, and saying so in the signature is the
    // only place that dependency is visible.
    const auto writeTo = [&](size_t deviceChannel, const float* samples) {
        if (deviceChannel >= deviceChannels.size()) return;
        deviceChannels[deviceChannel].write(samples, frames);
    };

    for (size_t streamChannel = 0; streamChannel < channels; ++streamChannel) {
        if (mapping.routes.empty()) {
            // Extract this channel from the interleaved stream (deinterleave).
            deinterleaveChannel(interleavedAudio, channelBuffer, frames,
                                channels, streamChannel);
            writeTo(mapping.deviceChannelStart + streamChannel, channelBuffer);
            continue;
        }

        // Deinterleaved once, however many device channels this one feeds:
        // that is the expensive half, and each of them wants the same buffer.
        // A stream channel with no route is not carried, and is not
        // deinterleaved either.
        bool deinterleaved = false;
        for (const ChannelRoute& route : mapping.routes) {
            if (route.streamChannel != streamChannel) continue;
            if (!deinterleaved) {
                deinterleaveChannel(interleavedAudio, channelBuffer, frames,
                                    channels, streamChannel);
                deinterleaved = true;
            }
            writeTo(route.deviceChannel, channelBuffer);
        }
    }
}

} // namespace AES67
