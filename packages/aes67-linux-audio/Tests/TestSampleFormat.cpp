//
// TestSampleFormat.cpp
// AES67 Linux audio
//
// The bytes a card is given, from the layouts ALSA documents
// (snd_pcm_format_t) and two's complement.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "SampleFormat.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace AES67::LinuxAudio;

namespace {

std::vector<uint8_t> encoded(SampleFormat format, float sample) {
    std::vector<uint8_t> bytes(bytesPerSample(format));
    encodeSamples(format, &sample, 1, bytes.data());
    return bytes;
}

float decoded(SampleFormat format, std::vector<uint8_t> bytes) {
    float sample = 0.0F;
    decodeSamples(format, bytes.data(), 1, &sample);
    return sample;
}

using Bytes = std::vector<uint8_t>;

constexpr SampleFormat kAll[] = {SampleFormat::S32, SampleFormat::S24In3, SampleFormat::S24In4,
                                 SampleFormat::Float, SampleFormat::S16};

}  // namespace

TEST_CASE("Half of full scale, in each layout") {
    CHECK(encoded(SampleFormat::S32, 0.5F) == Bytes{0x00, 0x00, 0x00, 0x40});
    CHECK(encoded(SampleFormat::S24In3, 0.5F) == Bytes{0x00, 0x00, 0x40});
    CHECK(encoded(SampleFormat::S24In4, 0.5F) == Bytes{0x00, 0x00, 0x40, 0x00});
    CHECK(encoded(SampleFormat::S16, 0.5F) == Bytes{0x00, 0x40});
    CHECK(encoded(SampleFormat::Float, 0.5F) == Bytes{0x00, 0x00, 0x00, 0x3F});
}

TEST_CASE("One step below zero is all ones") {
    CHECK(encoded(SampleFormat::S16, -1.0F / 32768.0F) == Bytes{0xFF, 0xFF});
    CHECK(encoded(SampleFormat::S24In3, -1.0F / 8388608.0F) == Bytes{0xFF, 0xFF, 0xFF});
    CHECK(decoded(SampleFormat::S24In3, {0xFF, 0xFF, 0xFF}) == -1.0F / 8388608.0F);
}

TEST_CASE("What is above full scale stays at it") {
    CHECK(encoded(SampleFormat::S16, 1.5F) == Bytes{0xFF, 0x7F});
    CHECK(encoded(SampleFormat::S16, -1.5F) == Bytes{0x00, 0x80});
    CHECK(encoded(SampleFormat::S32, 1.0F) == Bytes{0xFF, 0xFF, 0xFF, 0x7F});
    CHECK(encoded(SampleFormat::S24In3, 7.0F) == Bytes{0xFF, 0xFF, 0x7F});
    CHECK(encoded(SampleFormat::Float, 2.0F) == encoded(SampleFormat::Float, 1.0F));
}

TEST_CASE("Not a number is silence") {
    for (const SampleFormat format : kAll) {
        CHECK(encoded(format, std::numeric_limits<float>::quiet_NaN()) == encoded(format, 0.0F));
    }
}

TEST_CASE("The padding byte of S24_LE is not read") {
    CHECK(decoded(SampleFormat::S24In4, {0x00, 0x00, 0x40, 0xAA}) == 0.5F);
    CHECK(decoded(SampleFormat::S24In4, {0x00, 0x00, 0xC0, 0x00}) == -0.5F);
}

TEST_CASE("Every layout gives back what went in, to half a step") {
    for (const SampleFormat format : kAll) {
        const double step = format == SampleFormat::S16 ? 1.0 / 32768.0 : 1.0 / 8388608.0;
        for (int i = -99; i < 100; ++i) {
            const float sample = static_cast<float>(i) / 100.0F;
            CHECK(std::abs(decoded(format, encoded(format, sample)) - sample) <= step / 2.0);
        }
    }
}

TEST_CASE("The names are ALSA's, both ways") {
    for (const SampleFormat format : kAll) CHECK(formatFromName(formatName(format)) == format);
    CHECK(formatFromName("S24_3LE") == SampleFormat::S24In3);
    CHECK_FALSE(formatFromName("S24_3BE"));
    CHECK_FALSE(formatFromName(""));
}
