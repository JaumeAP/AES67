//
// TestResampler.cpp
// AES67 Linux audio
//
// A sine that goes in at one rate has to come out as the same sine at the
// other: same level, nothing added. The figures printed here are the ones the
// README states.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Resampler.h"
#include "support/Sine.h"

#include <algorithm>
#include <cmath>
#include <vector>

using namespace AES67::LinuxAudio;
using namespace AES67::LinuxAudio::Test;

namespace {

/// A sine through the resampler in blocks of `block` output frames, without
/// the filter's start.
std::vector<float> resampled(double frequency, double inRate, double outRate, double correction,
                             size_t frames, size_t block = 256) {
    Resampler resampler(inRate / outRate, 1, 4 * block + 64);
    resampler.setCorrection(correction);
    std::vector<float> in(4 * block + 64);
    std::vector<float> out(block);
    std::vector<float> signal;
    size_t position = 0;
    while (signal.size() < frames + 1024) {
        const size_t needed = resampler.inputFor(block);
        for (size_t i = 0; i < needed; ++i) {
            in[i] = sineAt(frequency, inRate, static_cast<double>(position++));
        }
        const float* inPointer = in.data();
        float* outPointer = out.data();
        resampler.process(&inPointer, needed, &outPointer, block);
        signal.insert(signal.end(), out.begin(), out.end());
    }
    signal.erase(signal.begin(), signal.begin() + 1024);
    signal.resize(frames);
    return signal;
}

SineFit through(double frequency, double inRate, double outRate, double correction) {
    // A correction reads the input faster, so the sine comes out higher.
    return fitSine(resampled(frequency, inRate, outRate, correction, 48000),
                   frequency * (1.0 + correction), outRate);
}

double decibels(double ratio) { return 20.0 * std::log10(ratio); }

}  // namespace

TEST_CASE("A sine keeps its level and gains nothing, 100 ppm off either way") {
    for (const double frequency : {1000.0, 10000.0}) {
        for (const double correction : {100e-6, -100e-6}) {
            const SineFit fit = through(frequency, 48000, 48000, correction);
            MESSAGE(frequency << " Hz, " << correction * 1e6 << " ppm: THD+N " << fit.residual
                              << " dB, level " << decibels(fit.level / 0.5) << " dB");
            CHECK(std::abs(decibels(fit.level / 0.5)) < 0.001);
            CHECK(fit.residual < -148.0);
        }
    }
}

TEST_CASE("The band is flat to 20 kHz") {
    for (const double frequency : {20.0, 100.0, 5000.0, 15000.0, 18000.0, 20000.0}) {
        const SineFit fit = through(frequency, 48000, 48000, 37e-6);
        MESSAGE(frequency << " Hz: " << decibels(fit.level / 0.5) << " dB, THD+N " << fit.residual);
        CHECK(std::abs(decibels(fit.level / 0.5)) < 0.001);
        CHECK(fit.residual < -148.0);
    }
}

TEST_CASE("Between nominal rates, up and down") {
    for (const auto& [in, out] : {std::pair{44100.0, 48000.0}, std::pair{48000.0, 44100.0},
                                  std::pair{48000.0, 96000.0}, std::pair{96000.0, 48000.0}}) {
        const SineFit fit = through(1000.0, in, out, 50e-6);
        MESSAGE(in << " to " << out << ": THD+N " << fit.residual << " dB");
        CHECK(std::abs(decibels(fit.level / 0.5)) < 0.001);
        CHECK(fit.residual < -148.0);
    }
}

TEST_CASE("What the slower rate cannot carry does not fold back into it") {
    // 30 kHz at 96 kHz would come out of 48 kHz as 18 kHz.
    const auto signal = resampled(30000.0, 96000, 48000, 0.0, 48000);
    double power = 0.0;
    for (const float sample : signal) power += static_cast<double>(sample) * sample;
    const double rms = std::sqrt(power / static_cast<double>(signal.size()));
    const double left = decibels(rms / (0.5 / std::sqrt(2.0)));
    MESSAGE("30 kHz comes through at " << left << " dB");
    CHECK(left < -156.0);
}

TEST_CASE("The ratio is what was asked for, to the frame, however long") {
    // At +100 ppm, a million frames of output read a million and one hundred.
    Resampler resampler(1.0, 1, 1024);
    resampler.setCorrection(100e-6);
    std::vector<float> in(1024);
    std::vector<float> out(250);
    const float* inPointer = in.data();
    float* outPointer = out.data();
    size_t read = 0;
    for (int block = 0; block < 4000; ++block) {
        const size_t needed = resampler.inputFor(250);
        resampler.process(&inPointer, needed, &outPointer, 250);
        read += needed;
    }
    CHECK(read >= 1000099);
    CHECK(read <= 1000101);
}

TEST_CASE("outputFor is the most that its input is enough for") {
    for (const double ratio : {1.0, 48000.0 / 44100.0, 0.5, 2.0}) {
        Resampler resampler(ratio, 1, 1024);
        resampler.setCorrection(83e-6);
        std::vector<float> in(1024);
        std::vector<float> out(2100);
        const float* inPointer = in.data();
        float* outPointer = out.data();
        for (size_t frames = 0; frames < 600; frames += 7) {
            const size_t most = resampler.outputFor(frames);
            REQUIRE(resampler.inputFor(most) <= frames);
            REQUIRE(resampler.inputFor(most + 1) > frames);
            resampler.process(&inPointer, frames, &outPointer, most);
        }
    }
}

TEST_CASE("A moving ratio leaves no step in the signal") {
    // The largest difference between two samples of a sine of level A is
    // 2 A sin(pi f / fs). A block that did not join on to the last would show
    // as more than that.
    Resampler resampler(1.0, 1, 512);
    std::vector<float> in(512);
    std::vector<float> out(64);
    size_t position = 0;
    float last = 0.0F;
    double largest = 0.0;
    for (int block = 0; block < 2000; ++block) {
        resampler.setCorrection(1000e-6 * std::sin(block * 0.05));
        const size_t needed = resampler.inputFor(64);
        for (size_t i = 0; i < needed; ++i) {
            in[i] = sineAt(1000.0, 48000, static_cast<double>(position++));
        }
        const float* inPointer = in.data();
        float* outPointer = out.data();
        resampler.process(&inPointer, needed, &outPointer, 64);
        for (const float sample : out) {
            if (block > 4) largest = std::max(largest, std::abs(static_cast<double>(sample - last)));
            last = sample;
        }
    }
    const double most = 2.0 * 0.5 * std::sin(std::numbers::pi * 1000.0 * 1.001 / 48000.0);
    CHECK(largest <= most * 1.0001);
}
