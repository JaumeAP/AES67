//
// PCMCodec.cpp
// AES67 macOS Driver
// See PCMCodec.h. Decoding has two implementations, selected at compile
// time: an Accelerate/vDSP path on Apple platforms, and a scalar fallback.
// Both must produce identical results — TestPCMCodec checks it. Encoding has
// one, the same everywhere; nearestCode() says why.
//
#include "PCMCodec.h"

#include <cstring>
#include <vector>

#if defined(__APPLE__)
// Use the modern (non-deprecated as of macOS 13.3) CBLAS interface.
#define ACCELERATE_NEW_LAPACK 1
#include <Accelerate/Accelerate.h>
#include <libkern/OSByteOrder.h>
#define AES67_HAVE_ACCELERATE 1
#endif

namespace AES67 {

namespace {
constexpr float kL16Scale = 32767.0f;    // 2^15 - 1, encode
constexpr float kL16Full  = 32768.0f;    // 2^15,     decode
constexpr float kL24Scale = 8388607.0f;  // 2^23 - 1, encode
constexpr float kL24Full  = 8388608.0f;  // 2^23,     decode

/// A sample to the nearest integer code of a format, halves away from zero. A
/// plain cast truncates: up to a whole code of error, always towards silence,
/// and a dead zone two codes wide around it.
///
/// Not vDSP, in the encoders alone: its conversions truncate or follow the
/// processor's rounding mode, which takes halves to even, and its clip turns
/// NaN into a different number on Intel and on Apple silicon. There are no
/// branches here, so the compiler vectorises the loops around it. Those are
/// slower than vDSP's on long buffers and take under a microsecond a packet.
///
/// Not a cast of x + 0.5 either: for the float just under a half that sum
/// rounds up to 1.0. What is left over after the cast below is exact.
inline int32_t nearestCode(float sample, float scale) {
    const float number = sample == sample ? sample : 0.0f;  // NaN is silence
    const float below = number > 1.0f ? 1.0f : number;
    const float scaled = (below < -1.0f ? -1.0f : below) * scale;
    const int32_t whole = static_cast<int32_t>(scaled);
    const float rest = scaled - static_cast<float>(whole);
    return whole + static_cast<int32_t>(rest >= 0.5f) - static_cast<int32_t>(rest <= -0.5f);
}

#if AES67_HAVE_ACCELERATE
/// Scratch space for the vDSP paths, per thread, reused across calls.
///
/// These used to be a std::vector built and destroyed inside each function,
/// which is one or two malloc/free pairs per RTP packet on a thread that must
/// not allocate at all: at 125 us that is up to 24k of each per second per
/// stream, on the receive and transmit threads, defeating the pre-allocation
/// the callers do precisely to avoid it. Per thread rather than per stream
/// because these are free functions with no object to hang a buffer off; the
/// buffer only ever grows, to the largest packet that thread has handled.
template <typename T>
T* scratch(size_t samples) {
    thread_local std::vector<T> buffer;
    if (buffer.size() < samples) buffer.resize(samples);
    return buffer.data();
}
#endif
} // namespace

// ============================================================================
// L16
// ============================================================================

void encodeL16BE(const float* audio, size_t totalSamples, uint8_t* payload) {
    for (size_t i = 0; i < totalSamples; ++i) {
        const int32_t s = nearestCode(audio[i], kL16Scale);
        payload[i * 2 + 0] = (s >> 8) & 0xFF;
        payload[i * 2 + 1] = s & 0xFF;
    }
}

void decodeL16BE(const uint8_t* payload, size_t totalSamples, float* audio) {
    if (totalSamples == 0) return;

#if AES67_HAVE_ACCELERATE
    int16_t* host = scratch<int16_t>(totalSamples);
    for (size_t i = 0; i < totalSamples; ++i) {
        uint16_t be;
        std::memcpy(&be, payload + i * 2, 2);
        host[i] = static_cast<int16_t>(OSSwapBigToHostInt16(be));
    }
    vDSP_vflt16(host, 1, audio, 1, totalSamples); // int16 -> float
    float inv = 1.0f / kL16Full;
    vDSP_vsmul(audio, 1, &inv, audio, 1, totalSamples);
#else
    for (size_t i = 0; i < totalSamples; ++i) {
        uint16_t raw = (static_cast<uint16_t>(payload[i * 2]) << 8) | payload[i * 2 + 1];
        int16_t s = static_cast<int16_t>(raw);
        audio[i] = s / kL16Full;
    }
#endif
}

// ============================================================================
// L24 — no native 24-bit type, so the byte<->int32 packing is scalar either
// way; only the float<->int32 arithmetic vectorises.
// ============================================================================

void encodeL24BE(const float* audio, size_t totalSamples, uint8_t* payload) {
    for (size_t i = 0; i < totalSamples; ++i) {
        const int32_t s = nearestCode(audio[i], kL24Scale);
        payload[i * 3 + 0] = (s >> 16) & 0xFF;
        payload[i * 3 + 1] = (s >> 8) & 0xFF;
        payload[i * 3 + 2] = s & 0xFF;
    }
}

void decodeL24BE(const uint8_t* payload, size_t totalSamples, float* audio) {
    if (totalSamples == 0) return;

#if AES67_HAVE_ACCELERATE
    int32_t* host = scratch<int32_t>(totalSamples);
    for (size_t i = 0; i < totalSamples; ++i) {
        uint32_t raw = (static_cast<uint32_t>(payload[i * 3]) << 24) |
                       (static_cast<uint32_t>(payload[i * 3 + 1]) << 16) |
                       (static_cast<uint32_t>(payload[i * 3 + 2]) << 8);
        host[i] = static_cast<int32_t>(raw) >> 8; // arithmetic shift, sign-extends
    }
    vDSP_vflt32(host, 1, audio, 1, totalSamples);
    float inv = 1.0f / kL24Full;
    vDSP_vsmul(audio, 1, &inv, audio, 1, totalSamples);
#else
    for (size_t i = 0; i < totalSamples; ++i) {
        uint32_t raw = (static_cast<uint32_t>(payload[i * 3]) << 24) |
                       (static_cast<uint32_t>(payload[i * 3 + 1]) << 16) |
                       (static_cast<uint32_t>(payload[i * 3 + 2]) << 8);
        int32_t s = static_cast<int32_t>(raw) >> 8;
        audio[i] = s / kL24Full;
    }
#endif
}

// ============================================================================
// Interleave — a strided copy, which cblas does natively.
// ============================================================================

// A strided copy is memory-bound, not arithmetic — the DSP win is in the
// float<->int conversions above, not here. cblas_scopy would do it, but its
// modern (non-deprecated) form needs macOS 13.3, above this driver's
// deployment target, so a plain strided loop is both simpler and portable.
void interleaveChannel(const float* src, float* dst, size_t frames,
                       size_t channels, size_t channel) {
    for (size_t f = 0; f < frames; ++f) {
        dst[f * channels + channel] = src[f];
    }
}

void deinterleaveChannel(const float* src, float* dst, size_t frames,
                         size_t channels, size_t channel) {
    for (size_t f = 0; f < frames; ++f) {
        dst[f] = src[f * channels + channel];
    }
}

} // namespace AES67
