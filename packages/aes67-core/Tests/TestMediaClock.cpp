//
// TestMediaClock.cpp
// AES67 Core
//
// RFC 7273 sec 5.2: the RTP timestamp of a "direct" media clock is the
// reference clock in samples since its epoch, modulo 2^32, plus the offset.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/MediaClock.h"

using namespace AES67::MediaClock;

TEST_CASE("The timestamp is the clock in samples") {
    CHECK(rtpTimestampAt(0, 48000, 0) == 0);
    CHECK(rtpTimestampAt(1'000'000'000ULL, 48000, 0) == 48000);
    CHECK(rtpTimestampAt(1'500'000'000ULL, 44100, 0) == 66150);
    // A sample at 48 kHz lasts 20833.3 ns, and the second begins after it.
    CHECK(rtpTimestampAt(20833, 48000, 0) == 0);
    CHECK(rtpTimestampAt(20834, 48000, 0) == 1);
}

TEST_CASE("It wraps at 2^32 samples and does not lose any at today's date") {
    // 1.8e9 s is January 2027. 1.8e9 * 48000 = 86400000000000, and
    // 86400000000000 mod 4294967296 = 2437873664. In nanoseconds times rate
    // that product does not fit in 64 bits.
    CHECK(rtpTimestampAt(1'800'000'000'000'000'000ULL, 48000, 0) == 2437873664U);
    CHECK(rtpTimestampAt(1'800'000'000'001'000'000ULL, 48000, 0) == 2437873664U + 48);
    // 4294967296 / 48000 = 89478.485333...: a nanosecond before, and at, the wrap.
    CHECK(rtpTimestampAt(89478'485'333'333ULL, 48000, 0) == 0xFFFFFFFFU);
    CHECK(rtpTimestampAt(89478'485'333'334ULL, 48000, 0) == 0);
}

TEST_CASE("The offset is added, modulo 2^32 as well") {
    CHECK(rtpTimestampAt(1'000'000'000ULL, 48000, 963214424) == 963262424);
    CHECK(rtpTimestampAt(1'000'000'000ULL, 48000, 0xFFFFFFFFU) == 47999);
}

TEST_CASE("The offset is read out of a=mediaclk") {
    CHECK(directOffset("direct=0") == 0);
    CHECK(directOffset("direct=963214424") == 963214424);
    CHECK(directOffset("direct=963214424 rate=48000") == 963214424);
    CHECK(directOffset("direct") == 0);
    CHECK(directOffset("sender") == 0);
    CHECK(directOffset("") == 0);
}
