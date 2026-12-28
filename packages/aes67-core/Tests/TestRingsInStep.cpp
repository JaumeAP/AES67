//
// TestRingsInStep.cpp
// AES67 core
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/RingsInStep.h"
#include "Shared/RingBuffer.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <numeric>
#include <vector>

using namespace AES67;
using AES67::RTP::RingsInStep;
using namespace std::chrono_literals;

namespace {

/// Three rings of 64, and a reader that is given the time.
struct Rings {
    std::array<SPSCRingBuffer<float>, 3> rings{SPSCRingBuffer<float>(64), SPSCRingBuffer<float>(64),
                                               SPSCRingBuffer<float>(64)};
    RingsInStep step;
    RingsInStep::TimePoint now{1h};

    explicit Rings(std::vector<size_t> channels) : step(std::move(channels), 5ms) {}

    /// Samples that say which they are, from `first` on.
    void write(size_t ring, size_t count, float first = 0.0f) {
        std::vector<float> samples(count);
        std::iota(samples.begin(), samples.end(), first);
        rings[ring].write(samples.data(), count);
    }
    size_t level(size_t wanted) { return step.level(rings, wanted, now); }

    /// Reads as a sender does, `wanted` at the most, from the first `count`
    /// rings. The first sample of each, and nothing when there is none.
    std::vector<float> read(size_t wanted, size_t count) {
        const size_t frames = level(wanted);
        std::vector<float> firsts;
        for (size_t ring = 0; frames > 0 && ring < count; ++ring) {
            std::vector<float> samples(frames);
            rings[ring].read(samples.data(), frames);
            firsts.push_back(samples.front());
        }
        return firsts;
    }
    size_t held(size_t ring) const { return rings[ring].available(); }
};

} // namespace

TEST_CASE("Each Ring Gives What The Emptiest One Has, And No More Than Is Wanted") {
    Rings all({0, 2});
    CHECK(all.level(8) == 0);
    all.write(0, 20);
    CHECK(all.level(8) == 0);
    all.write(2, 5);
    CHECK(all.level(8) == 5);   // ring 1 is not one of them
    all.write(2, 15);
    CHECK(all.level(8) == 8);
    CHECK(all.step.corrections() == 0);
    CHECK(all.held(0) == 20);
    CHECK(all.held(2) == 20);

    CHECK(Rings({}).level(8) == 8);
}

TEST_CASE("What Was In Step Before The Gap Stays So, And What Comes After It Is Again") {
    Rings all({0, 1, 2});
    // The same thirty in each, and then a block of ten that ring 1 loses all of
    // and ring 2 the last six of. What comes next has a place in all of them.
    for (size_t ring = 0; ring < 3; ++ring) all.write(ring, 30);
    all.write(0, 10, 30.0f);
    all.write(2, 4, 30.0f);

    float next = 40.0f;
    for (int packet = 0; packet < 20; ++packet) {
        CAPTURE(packet);
        const std::vector<float> firsts = all.read(4, 3);
        REQUIRE(firsts.size() == 3);
        CHECK(firsts[0] == firsts[1]);
        CHECK(firsts[0] == firsts[2]);
        for (size_t ring = 0; ring < 3; ++ring) all.write(ring, 4, next);
        next += 4.0f;
        all.now += 1ms;
    }
    CHECK(all.step.corrections() == 1);
    for (size_t ring = 0; ring < 3; ++ring) CHECK(all.held(ring) == 30);
}

TEST_CASE("A Ring That Is Left Behind Empty Empties The Others") {
    // After an overrun and a pause: nobody writes, and what is left in one
    // would come out with the next audio of the other.
    Rings all({0, 1});
    all.write(1, 48);
    CHECK(all.level(16) == 0);
    all.now += 4ms;
    CHECK(all.level(16) == 0);
    CHECK(all.held(1) == 48);
    all.now += 1ms;
    CHECK(all.level(16) == 0);
    CHECK(all.held(1) == 0);
    CHECK(all.step.corrections() == 1);
}

TEST_CASE("The Middle Of A Block Is No Difference That Stays") {
    Rings all({0, 1, 2});
    for (size_t ring = 0; ring < 3; ++ring) all.write(ring, 16);

    // A reader that is late catches up while one is written: many reads, and
    // no time between them.
    all.write(0, 32, 16.0f);
    for (int packet = 0; packet < 8; ++packet) {
        CHECK(all.read(2, 3).size() == 3);
        all.now += 20us;
    }
    CHECK(all.held(0) == 32);
    all.write(1, 32, 16.0f);
    all.write(2, 32, 16.0f);
    for (int packet = 0; packet < 16; ++packet) {
        const std::vector<float> firsts = all.read(2, 3);
        CHECK(firsts == std::vector<float>(3, 16.0f + 2.0f * static_cast<float>(packet)));
        all.now += 1ms;
    }
    CHECK(all.step.corrections() == 0);

    // The same difference at every other look, for longer than one that stays.
    for (int block = 0; block < 12; ++block) {
        all.write(0, 8);
        all.level(8);
        all.now += 1ms;
        all.write(1, 8);
        all.write(2, 8);
        all.read(8, 3);
        all.now += 1ms;
    }
    CHECK(all.step.corrections() == 0);
}

TEST_CASE("A Look In The Middle Of A Block Does Not Put Off What Is Known To Be Out Of Step") {
    Rings all({0, 1});
    all.write(0, 28);
    all.write(1, 20);
    // Known after 5 ms, and then 8 are left up to the gap.
    for (int packet = 0; packet < 6; ++packet) {
        all.read(2, 2);
        all.now += 1ms;
    }
    for (int packet = 0; packet < 4; ++packet) {
        all.write(0, 2);
        all.read(2, 2);
        all.write(1, 2);
        all.now += 1ms;
    }
    CHECK(all.step.corrections() == 0);
    all.read(2, 2);
    CHECK(all.step.corrections() == 1);
    CHECK(all.held(0) == all.held(1));
}
