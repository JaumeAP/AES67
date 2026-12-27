//
// MediaClock.h
// AES67 Core
//
// The RTP timestamp a media clock shows at a given time.
//
// "a=mediaclk:direct=<offset>" (RFC 7273 sec 5.2) says that the RTP timestamp
// is the reference clock itself, counted in samples since its epoch, modulo
// 2^32, plus the offset. A receiver that is locked to the same reference works
// out from the timestamp alone when a sample was taken, so a sender that
// writes that line has to start from this value and not from zero.
//
// Freestanding arithmetic: no clock and no platform.
//
#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace AES67 {
namespace MediaClock {

/// Samples since the epoch at `timeNs`, modulo 2^32, plus `offset`.
///
/// Whole seconds and the rest are multiplied apart: today's nanoseconds times
/// 48000 is some 8e22, and a 64-bit product ends at 1.8e19.
constexpr uint32_t rtpTimestampAt(uint64_t timeNs, uint32_t sampleRate, uint32_t offset) {
    constexpr uint64_t kNsPerSecond = 1'000'000'000ULL;
    const uint64_t samples = (timeNs / kNsPerSecond) * sampleRate +
                             (timeNs % kNsPerSecond) * sampleRate / kNsPerSecond;
    return static_cast<uint32_t>(samples) + offset;
}

/// The offset in the value of an a=mediaclk attribute: "direct=963214424" is
/// 963214424. Zero for a bare "direct" and for every other kind of clock,
/// which promises nothing about the timestamp.
constexpr uint32_t directOffset(std::string_view mediaClock) {
    constexpr std::string_view kDirect = "direct=";
    const size_t at = mediaClock.find(kDirect);
    if (at == std::string_view::npos) return 0;

    uint32_t offset = 0;
    for (const char c : mediaClock.substr(at + kDirect.size())) {
        if (c < '0' || c > '9') break;
        offset = offset * 10 + static_cast<uint32_t>(c - '0');
    }
    return offset;
}

} // namespace MediaClock
} // namespace AES67
