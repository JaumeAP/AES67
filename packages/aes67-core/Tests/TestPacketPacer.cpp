// Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.
//
// TestPacketPacer.cpp
// The send timeline against two clocks the test drives by hand.
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/PacketPacer.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>

using AES67::PacketPacer;

namespace {

constexpr int64_t kPeriod = 1'000'000;
constexpr int64_t kSecond = 1'000'000'000;

struct Bench {
    int64_t monotonic = kSecond;
    int64_t reference = 1'700'000'000 * kSecond;
    double referencePpm = 0.0;
    bool referenceReadable = true;

    PacketPacer pacer{[this] { return static_cast<uint64_t>(monotonic); },
                      [this] { return referenceReadable ? static_cast<uint64_t>(reference) : 0; },
                      kPeriod, kSecond};

    Bench() { pacer.start(); }

    int64_t step() {
        const int64_t deadline = pacer.nextDeadline();
        monotonic += kPeriod;
        reference += std::llround(static_cast<double>(kPeriod) * (1.0 + referencePpm / 1e6));
        return deadline;
    }
    void run(int64_t periods) {
        for (int64_t i = 0; i < periods; ++i) step();
    }
};

} // namespace

TEST_CASE("Clocks that agree give one period per packet") {
    Bench b;
    const auto first = b.pacer.nextDeadline();
    CHECK(b.pacer.nextDeadline() - first == kPeriod);
    CHECK(b.pacer.rate() == 1.0);
}

TEST_CASE("A slow reference lengthens the period to match") {
    Bench b;
    b.referencePpm = -100.0;
    b.run(600'000);
    CHECK(std::abs(b.pacer.rate() - 1.0 / (1.0 - 100e-6)) < 1e-6);
}

TEST_CASE("A short slip is absorbed rather than followed") {
    Bench b;
    b.run(5'000);
    b.reference += 1'000'000;
    b.run(1'000);
    CHECK(std::abs(b.pacer.rate() - 1.0) < 100e-6);
}

TEST_CASE("A step of the reference, either way, is not a rate") {
    Bench b;
    b.run(5'000);
    b.reference += 10 * kSecond;
    b.run(1'000);
    CHECK(b.pacer.rate() == 1.0);
    b.reference -= 10 * kSecond;
    b.run(3'000);
    CHECK(b.pacer.rate() == 1.0);
}

TEST_CASE("A correction after hours in step puts no jump in the deadlines") {
    Bench b;
    b.run(int64_t{8} * 3600 * 1000);
    b.referencePpm = -10.0;
    int64_t previous = b.step();
    int64_t worst = 0;
    for (int i = 1; i < 300'000; ++i) {
        const int64_t deadline = b.step();
        worst = std::max(worst, std::abs(deadline - previous - kPeriod));
        previous = deadline;
    }
    CHECK(worst <= 2'000);
    // Smooth is not enough: a pacer that never moved would pass the line above.
    CHECK(std::abs(b.pacer.rate() - 1.0 / (1.0 - 10e-6)) < 1e-8);
}

TEST_CASE("A late caller is told how late") {
    Bench b;
    b.pacer.nextDeadline();
    CHECK(b.pacer.behindNs() == 0);
    b.monotonic += 5 * kPeriod;
    b.pacer.nextDeadline();
    CHECK(b.pacer.behindNs() == 3 * kPeriod);
}

TEST_CASE("A reference that cannot be read holds the rate and is reported") {
    Bench b;
    b.referencePpm = -100.0;
    b.run(300'000);
    const double before = b.pacer.rate();

    b.referenceReadable = false;
    b.run(5'000);
    CHECK(b.pacer.referenceLost());
    CHECK(b.pacer.rate() == before);

    b.referenceReadable = true;
    b.run(5'000);
    CHECK_FALSE(b.pacer.referenceLost());
    CHECK(std::abs(b.pacer.rate() - before) < 1e-6);
}
