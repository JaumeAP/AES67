//
// TestDiscardTogether.cpp
// AES67 core
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/DiscardTogether.h"
#include "Shared/RingBuffer.hpp"

#include <array>
#include <vector>

using namespace AES67;

namespace {

struct Rings {
    std::array<SPSCRingBuffer<float>, 3> rings{SPSCRingBuffer<float>(8), SPSCRingBuffer<float>(8),
                                               SPSCRingBuffer<float>(8)};
    void write(size_t ring, size_t count) {
        const std::vector<float> samples(count, 0.5f);
        rings[ring].write(samples.data(), count);
    }
};

} // namespace

TEST_CASE("The Channels Read Are Emptied, However Full, And No Other") {
    Rings all;
    all.write(0, 8);
    all.write(1, 8);
    all.write(2, 3);
    CHECK(RTP::discardTogether(all.rings, {0, 2}, [] {}));
    CHECK(all.rings[0].isEmpty());
    CHECK(all.rings[1].isFull());
    CHECK(all.rings[2].isEmpty());

    // And go on taking what is written.
    all.write(0, 8);
    CHECK(all.rings[0].isFull());
    CHECK(RTP::discardTogether(all.rings, {}, [] {}));
}

TEST_CASE("Channels Emptied In The Middle Of A Block Are Emptied Again") {
    Rings all;
    all.write(0, 4);   // of a block whose other half comes during the pause
    int pauses = 0;
    CHECK(RTP::discardTogether(all.rings, {0, 1}, [&] {
        if (++pauses == 1) all.write(1, 4);
    }));
    CHECK(pauses == 2);
    CHECK(all.rings[0].available() == all.rings[1].available());

    // A whole block that comes then is kept: they are in step.
    CHECK(RTP::discardTogether(all.rings, {0, 1}, [&] {
        all.write(0, 4);
        all.write(1, 4);
    }));
    CHECK(all.rings[0].available() == 4);
    CHECK(all.rings[1].available() == 4);

    // One that nobody writes any more is never in step, and it is not for ever.
    CHECK_FALSE(RTP::discardTogether(all.rings, {0, 1}, [&] { all.write(0, 1); }));
}
