//
// TestRingsInStep.cpp
// AES67 core
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/RingsInStep.h"
#include "Shared/RingBuffer.hpp"

#include <array>
#include <cstddef>
#include <numeric>
#include <vector>

using namespace AES67;
using AES67::RTP::RingsInStep;

namespace {

struct Rings {
    std::array<SPSCRingBuffer<float>, 3> rings{SPSCRingBuffer<float>(64), SPSCRingBuffer<float>(64),
                                               SPSCRingBuffer<float>(64)};

    /// Samples that say which they are, from `first` on.
    void write(size_t ring, size_t count, float first = 0.0f) {
        std::vector<float> samples(count);
        std::iota(samples.begin(), samples.end(), first);
        rings[ring].write(samples.data(), count);
    }
    /// What a reader does: the same number from each.
    void take(size_t ring, size_t count) {
        std::vector<float> samples(count);
        rings[ring].read(samples.data(), count);
    }
    float next(size_t ring) {
        float sample = -1.0f;
        rings[ring].read(&sample, 1);
        return sample;
    }
    size_t held(size_t ring) const { return rings[ring].available(); }
};

} // namespace

TEST_CASE("Each Ring Gives What The Emptiest One Has, And No More Than Is Wanted") {
    Rings all;
    RingsInStep step({0, 2}, 5);
    CHECK(step.level(all.rings, 8) == 0);
    all.write(0, 20);
    CHECK(step.level(all.rings, 8) == 0);
    all.write(2, 5);
    CHECK(step.level(all.rings, 8) == 5);   // ring 1 is not one of them
    all.write(2, 15);
    CHECK(step.level(all.rings, 8) == 8);
    CHECK(step.corrections() == 0);
    CHECK(all.held(0) == 20);
    CHECK(all.held(2) == 20);

    CHECK(RingsInStep({}, 5).level(all.rings, 8) == 8);
}

TEST_CASE("A Difference That Stays Is Dropped From The Fuller Rings") {
    Rings all;
    RingsInStep step({0, 1, 2}, 3);
    all.write(0, 30);
    all.write(1, 20, 10.0f);   // lost its first ten
    all.write(2, 26, 4.0f);

    // While they are read and written as before, which leaves it as it is.
    for (int time = 0; time < 2; ++time) {
        CHECK(step.level(all.rings, 4) == 4);
        for (size_t ring = 0; ring < 3; ++ring) {
            all.take(ring, 4);
            all.write(ring, 4, 30.0f + 4.0f * static_cast<float>(time));
        }
        CHECK(step.corrections() == 0);
        CHECK(all.held(0) == 30);
    }

    CHECK(step.level(all.rings, 4) == 4);
    CHECK(step.corrections() == 1);
    for (size_t ring = 0; ring < 3; ++ring) {
        CAPTURE(ring);
        CHECK(all.held(ring) == 20);
        CHECK(all.next(ring) == 18.0f);   // the same moment in all of them
    }

    // Level, they are left alone.
    for (int time = 0; time < 10; ++time) CHECK(step.level(all.rings, 4) == 4);
    CHECK(step.corrections() == 1);
    CHECK(all.held(0) == 19);
}

TEST_CASE("A Ring That Is Left Behind Empty Empties The Others") {
    // After an overrun and a pause: nobody writes, and what is left in one
    // would come out with the next audio of the other.
    Rings all;
    RingsInStep step({0, 1}, 3);
    all.write(1, 48);
    for (int time = 0; time < 3; ++time) CHECK(step.level(all.rings, 16) == 0);
    CHECK(all.held(1) == 0);
    CHECK(step.corrections() == 1);
}

TEST_CASE("The Middle Of A Block Is No Difference That Stays") {
    Rings all;
    RingsInStep step({0, 1, 2}, 3);

    // Seen in the middle of every other block, or of each but at another ring.
    for (int block = 0; block < 12; ++block) {
        const bool each = block >= 6;
        all.write(0, 8);
        if (each && block % 2 == 0) all.write(1, 8);
        step.level(all.rings, 8);
        if (!each || block % 2 != 0) all.write(1, 8);
        all.write(2, 8);
        if (!each) step.level(all.rings, 8);
        for (size_t ring = 0; ring < 3; ++ring) all.take(ring, 8);
    }
    CHECK(step.corrections() == 0);
}
