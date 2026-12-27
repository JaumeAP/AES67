//
// SampleFormat.h
// AES67 Linux audio
//
// The sample layouts a sound card takes, to and from the float the rest of
// the program works in. All little endian, which is what every machine this
// runs on is.
//
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace AES67::LinuxAudio {

enum class SampleFormat {
    S32,       ///< 32 bits in four bytes
    S24In3,    ///< 24 bits packed in three bytes
    S24In4,    ///< 24 bits in the low three bytes of four
    Float,     ///< 32-bit float, full scale at 1.0
    S16        ///< 16 bits in two bytes
};

size_t bytesPerSample(SampleFormat format);

/// ALSA's own name for it: "S32_LE", "S24_3LE", "S24_LE", "FLOAT_LE", "S16_LE".
const char* formatName(SampleFormat format);
std::optional<SampleFormat> formatFromName(const std::string& name);

/// `count` samples into the card's layout. What is above full scale is held at
/// full scale rather than wrapped.
void encodeSamples(SampleFormat format, const float* in, size_t count, uint8_t* out);

void decodeSamples(SampleFormat format, const uint8_t* in, size_t count, float* out);

}  // namespace AES67::LinuxAudio
