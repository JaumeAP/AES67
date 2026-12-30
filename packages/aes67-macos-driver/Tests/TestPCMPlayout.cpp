//
// TestPCMPlayout.cpp
// AES67 macOS Driver
// A packet's payload to interleaved float, and from there to the device rings.
// No sockets and no threads.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/PCMPlayout.h"
#include "support/RingBuffers.h"

#include <cstdint>
#include <vector>

using namespace AES67;

namespace {

/// What a ring holds, read out of it.
std::vector<float> drain(SPSCRingBuffer<float>& ring) {
    std::vector<float> samples(ring.available());
    if (!samples.empty()) ring.read(samples.data(), samples.size());
    return samples;
}

size_t ringsWritten(const DeviceRings& rings) {
    size_t written = 0;
    for (const auto& ring : rings) written += ring.available() > 0 ? 1 : 0;
    return written;
}

const auto always = [](size_t) { return true; };

// Two frames of two channels: ch0 = {1, 3}, ch1 = {2, 4}.
const std::vector<float> kStereo{1.0f, 2.0f, 3.0f, 4.0f};

} // namespace

TEST_CASE("L16 and L24 payloads become interleaved float, full scale 2^(n-1)") {
    std::vector<float> audio(kMaxFramesPerPacket * 2, 9.0f);

    const uint8_t l16[] = {0x40, 0x00, 0xC0, 0x00, 0x80, 0x00, 0x00, 0x00};
    REQUIRE(decodePayload("L16", l16, sizeof(l16), 2, audio.data()) == 2);
    CHECK(audio[0] == 0.5f);
    CHECK(audio[1] == -0.5f);
    CHECK(audio[2] == -1.0f);
    CHECK(audio[3] == 0.0f);
    CHECK(audio[4] == 9.0f);

    const uint8_t l24[] = {0x40, 0x00, 0x00, 0xC0, 0x00, 0x00};
    REQUIRE(decodePayload("L24", l24, sizeof(l24), 2, audio.data()) == 1);
    CHECK(audio[0] == 0.5f);
    CHECK(audio[1] == -0.5f);
    CHECK(audio[2] == -1.0f); // left from the L16 block
}

TEST_CASE("bytes past the last whole frame are left out") {
    std::vector<float> audio(kMaxFramesPerPacket * 2, 9.0f);
    const uint8_t payload[] = {0x40, 0x00, 0x40, 0x00, 0x40, 0x00, 0x40};

    CHECK(decodePayload("L16", payload, sizeof(payload), 2, audio.data()) == 1);
    CHECK(audio[2] == 9.0f);
}

TEST_CASE("nothing is decoded from what is not a packet of this stream") {
    std::vector<float> audio((kMaxFramesPerPacket + 1) * 1, 9.0f);
    const std::vector<uint8_t> payload((kMaxFramesPerPacket + 1) * 3, 0x40);

    CHECK(decodePayload("AM824", payload.data(), 6, 1, audio.data()) == 0);
    CHECK(decodePayload("", payload.data(), 6, 1, audio.data()) == 0);
    CHECK(decodePayload("L24", payload.data(), 6, 0, audio.data()) == 0);
    CHECK(decodePayload("L24", payload.data(), 2, 1, audio.data()) == 0);
    CHECK(decodePayload("L24", payload.data(), payload.size(), 1, audio.data()) == 0);
    CHECK(audio[0] == 9.0f);

    // One frame fewer is the widest packet there is.
    CHECK(decodePayload("L24", payload.data(), kMaxFramesPerPacket * 3, 1, audio.data())
          == kMaxFramesPerPacket);
}

TEST_CASE("without routes the stream takes a block of device channels") {
    DeviceRings rings = makeRings(16);
    ChannelMapping mapping;
    mapping.deviceChannelStart = 5;

    playToDevice(kStereo.data(), 2, 2, mapping, rings, always);

    CHECK(ringsWritten(rings) == 2);
    CHECK(drain(rings[5]) == std::vector<float>{1.0f, 3.0f});
    CHECK(drain(rings[6]) == std::vector<float>{2.0f, 4.0f});
}

TEST_CASE("routes carry a stream channel to several device channels, or to none") {
    DeviceRings rings = makeRings(16);
    ChannelMapping mapping;
    mapping.deviceChannelStart = 5; // not used once there are routes
    mapping.routes = {{1, 9}, {1, 127}, {1, 128}, {2, 3}};

    playToDevice(kStereo.data(), 2, 2, mapping, rings, always);

    // Channel 0 has no route, channel 2 is not in the stream, 128 is not a channel.
    CHECK(ringsWritten(rings) == 2);
    CHECK(drain(rings[9]) == std::vector<float>{2.0f, 4.0f});
    CHECK(drain(rings[127]) == std::vector<float>{2.0f, 4.0f});
}

TEST_CASE("a block that runs past the last device channel is not written at all") {
    DeviceRings rings = makeRings(16);
    ChannelMapping mapping;
    size_t asked = 0;
    const auto count = [&](size_t) { ++asked; return true; };

    mapping.deviceChannelStart = 127;
    playToDevice(kStereo.data(), 2, 2, mapping, rings, count);
    CHECK(ringsWritten(rings) == 0);
    CHECK(asked == 0);

    mapping.deviceChannelStart = 126;
    playToDevice(kStereo.data(), 2, 2, mapping, rings, count);
    CHECK(ringsWritten(rings) == 2);
    CHECK(asked == 1);
}

TEST_CASE("more frames than a packet may carry are not written") {
    DeviceRings rings = makeRings(kMaxFramesPerPacket + 8);
    const std::vector<float> audio(kMaxFramesPerPacket + 1, 0.25f);
    const ChannelMapping mapping;
    size_t asked = 0;
    const auto count = [&](size_t) { ++asked; return true; };

    playToDevice(audio.data(), kMaxFramesPerPacket + 1, 1, mapping, rings, count);
    CHECK(ringsWritten(rings) == 0);
    CHECK(asked == 0);

    playToDevice(audio.data(), kMaxFramesPerPacket, 1, mapping, rings, count);
    CHECK(rings[0].available() == kMaxFramesPerPacket);
}

TEST_CASE("what makes room is asked for the block's frames, and may refuse it") {
    DeviceRings rings = makeRings(16);
    const ChannelMapping mapping;
    size_t frames = 0;

    playToDevice(kStereo.data(), 2, 2, mapping, rings, [&](size_t n) {
        frames = n;
        return false;
    });

    CHECK(frames == 2);
    CHECK(ringsWritten(rings) == 0);
}
