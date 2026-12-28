#include "SampleFormat.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace AES67::LinuxAudio {
namespace {

struct NamedFormat {
    SampleFormat format;
    const char* name;
};

constexpr std::array<NamedFormat, 5> kFormats{{
    {SampleFormat::S32, "S32_LE"},
    {SampleFormat::S24In3, "S24_3LE"},
    {SampleFormat::S24In4, "S24_LE"},
    {SampleFormat::Float, "FLOAT_LE"},
    {SampleFormat::S16, "S16_LE"},
}};

/// How many bits of the sample count, and full scale with them.
double fullScale(SampleFormat format) {
    switch (format) {
        case SampleFormat::S32: return 2147483648.0;
        case SampleFormat::S24In3:
        case SampleFormat::S24In4: return 8388608.0;
        case SampleFormat::S16: return 32768.0;
        case SampleFormat::Float: break;
    }
    return 1.0;
}

/// Not a number reads as silence: a card must not be sent whatever the
/// conversion of one gives.
int32_t toInteger(float sample, double scale) {
    if (std::isnan(sample)) return 0;
    const double scaled = std::nearbyint(static_cast<double>(sample) * scale);
    return static_cast<int32_t>(std::clamp(scaled, -scale, scale - 1.0));
}

void putBytes(uint8_t* out, int32_t value, size_t bytes) {
    const auto bits = static_cast<uint32_t>(value);
    for (size_t i = 0; i < bytes; ++i) out[i] = static_cast<uint8_t>(bits >> (8 * i));
}

/// Sign-extended from its own top bit; the padding byte of S24_LE is not read,
/// since a card may leave anything there.
int32_t getBytes(const uint8_t* in, size_t bytes) {
    uint32_t bits = 0;
    for (size_t i = 0; i < bytes; ++i) bits |= static_cast<uint32_t>(in[i]) << (8 * i);
    const uint32_t sign = 1U << (8 * bytes - 1);
    return static_cast<int32_t>((bits ^ sign) - sign);
}

}  // namespace

size_t bytesPerSample(SampleFormat format) {
    switch (format) {
        case SampleFormat::S24In3: return 3;
        case SampleFormat::S16: return 2;
        case SampleFormat::S32:
        case SampleFormat::S24In4:
        case SampleFormat::Float: break;
    }
    return 4;
}

const char* formatName(SampleFormat format) {
    return std::find_if(kFormats.begin(), kFormats.end(),
                        [&](const NamedFormat& known) { return known.format == format; })
        ->name;
}

std::optional<SampleFormat> formatFromName(const std::string& name) {
    for (const NamedFormat& known : kFormats) {
        if (name == known.name) return known.format;
    }
    return std::nullopt;
}

void encodeSamples(SampleFormat format, const float* in, size_t count, uint8_t* out) {
    if (format == SampleFormat::Float) {
        for (size_t i = 0; i < count; ++i) {
            const float held = std::isnan(in[i]) ? 0.0F : std::clamp(in[i], -1.0F, 1.0F);
            std::memcpy(out + 4 * i, &held, sizeof(held));
        }
        return;
    }
    const size_t stride = bytesPerSample(format);
    const double scale = fullScale(format);
    for (size_t i = 0; i < count; ++i) putBytes(out + stride * i, toInteger(in[i], scale), stride);
}

void decodeSamples(SampleFormat format, const uint8_t* in, size_t count, float* out) {
    if (format == SampleFormat::Float) {
        std::memcpy(out, in, count * sizeof(float));
        return;
    }
    const size_t stride = bytesPerSample(format);
    const size_t used = format == SampleFormat::S24In4 ? 3 : stride;
    const double scale = 1.0 / fullScale(format);
    for (size_t i = 0; i < count; ++i) {
        out[i] = static_cast<float>(getBytes(in + stride * i, used) * scale);
    }
}

}  // namespace AES67::LinuxAudio
