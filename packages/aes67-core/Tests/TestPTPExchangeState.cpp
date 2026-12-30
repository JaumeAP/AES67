//
// TestPTPExchangeState.cpp
// AES67 Core tests
// Which Sync and which answer belong to each other, and the path delay.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPDelayExchange.h"

#include <cstdint>
#include <optional>

using AES67::PTPDelayExchange;
using AES67::PTPDelayTimes;

namespace {
const auto at = [](uint64_t ns) { return [ns] { return ns; }; };
constexpr int64_t kHalfNs = 0x8000;  // of a correctionField, 2^-16 ns a step
}  // namespace

TEST_CASE("A two-step Sync is complete with its Follow_Up and no other") {
    PTPDelayExchange exchange;
    CHECK_FALSE(exchange.sync(7, 2000, kHalfNs, true, std::nullopt));
    CHECK_FALSE(exchange.followUp(8, 1000, 0));

    // The two halves of a nanosecond add up.
    const auto times = exchange.followUp(7, 1000, kHalfNs);
    REQUIRE(times);
    CHECK(times->t1Ns == 1001);
    CHECK(times->t2Ns == 2000);
    CHECK_FALSE(exchange.followUp(7, 1000, 0));
}

TEST_CASE("A Follow_Up with no usable t1 ends the wait") {
    PTPDelayExchange exchange;
    CHECK_FALSE(exchange.sync(7, 2000, 0, true, std::nullopt));
    CHECK_FALSE(exchange.followUp(7, std::nullopt, 0));
    CHECK_FALSE(exchange.followUp(7, 1000, 0));
}

TEST_CASE("Nothing is asked before a whole Sync, nor after the parent is gone") {
    PTPDelayExchange exchange;
    CHECK_FALSE(exchange.request(at(1)));
    REQUIRE(exchange.sync(1, 2000, 0, false, 1000));
    CHECK(exchange.request(at(3000)) == 1);

    exchange.forget();
    CHECK_FALSE(exchange.response(1, 4000));
    CHECK_FALSE(exchange.request(at(5000)));

    // The ids go on.
    REQUIRE(exchange.sync(2, 2000, 0, false, 1000));
    CHECK(exchange.request(at(3000)) == 2);
}

TEST_CASE("An answer is measured with the Sync before its request, once") {
    PTPDelayExchange exchange;
    REQUIRE(exchange.sync(1, 2000, 0, false, 1000));
    REQUIRE(exchange.request(at(5000)));
    REQUIRE(exchange.sync(2, 9000, 0, false, 8000));

    CHECK_FALSE(exchange.response(9, 6000));
    const auto times = exchange.response(1, 6000);
    REQUIRE(times);
    CHECK(times->sync.t1Ns == 1000);
    CHECK(times->sync.t2Ns == 2000);
    CHECK(times->t3Ns == 5000);
    CHECK(times->t4Ns == 6000);
    CHECK_FALSE(exchange.response(1, 6000));
}

TEST_CASE("A zero t4 and a dropped request end the wait") {
    PTPDelayExchange exchange;
    REQUIRE(exchange.sync(1, 2000, 0, false, 1000));
    REQUIRE(exchange.request(at(5000)));
    CHECK_FALSE(exchange.response(1, std::nullopt));
    CHECK_FALSE(exchange.response(1, 6000));

    REQUIRE(exchange.request(at(5000)));
    exchange.dropRequest();
    CHECK_FALSE(exchange.response(2, 6000));
}

TEST_CASE("The path delay is the mean of the two ways, less the drift") {
    const PTPDelayTimes times{{1000, 1600}, 101600, 102000};
    CHECK(times.meanPathDelayNs(0.0) == 500);
    CHECK(times.meanPathDelayNs(200e-6) == 510);

    // Centuries apart, the sum of the two ways does not fit in 64 bits.
    const PTPDelayTimes far{{0, 6'000'000'000'000'000'000}, 0, 6'000'000'000'000'000'000};
    CHECK(far.meanPathDelayNs(0.0) == 6'000'000'000'000'000'000);
}
