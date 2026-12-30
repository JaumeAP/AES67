//
// TestPTPPeerDelayExchange.cpp
// AES67 Core tests
// Which answers belong to the Pdelay_Req in flight, and the link delay.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPPeerDelayExchange.h"

#include <cstdint>

using AES67::PTPPeerDelayExchange;
using AES67::PTPPortIdentity;

namespace {
const auto at = [](uint64_t ns) { return [ns] { return ns; }; };

PTPPortIdentity port(uint16_t number) {
    PTPPortIdentity identity;
    identity.portNumber = number;
    return identity;
}

constexpr int64_t kNs = 0x10000;  // of a correctionField
}  // namespace

TEST_CASE("A one-step answer completes the exchange, once") {
    PTPPeerDelayExchange exchange;
    const uint16_t id = exchange.request(at(1000));
    const auto answer = exchange.response(id, port(1), 0, 2000, 200 * kNs, false);
    REQUIRE(answer);
    CHECK(answer->linkDelayNs == 400);
    CHECK_FALSE(exchange.response(id, port(1), 0, 2000, 0, false));
}

TEST_CASE("A two-step answer takes the turnaround from the Follow_Up of its responder") {
    PTPPeerDelayExchange exchange;
    const uint16_t id = exchange.request(at(1000));
    const auto first = exchange.response(id, port(1), 5000, 2000, 50 * kNs, true);
    REQUIRE(first);
    CHECK_FALSE(first->linkDelayNs);

    CHECK_FALSE(exchange.followUp(id, port(2), 5100, 0));
    CHECK_FALSE(exchange.followUp(id + 1, port(1), 5100, 0));
    const auto second = exchange.followUp(id, port(1), 5100, 50 * kNs);
    REQUIRE(second);
    CHECK(second->linkDelayNs == 400);
    CHECK_FALSE(exchange.followUp(id, port(1), 5100, 0));
}

TEST_CASE("An old, a dropped and an unasked request take no answer") {
    PTPPeerDelayExchange exchange;
    CHECK_FALSE(exchange.response(0, port(1), 0, 2000, 0, false));

    const uint16_t old = exchange.request(at(1000));
    const uint16_t id = exchange.request(at(1500));
    CHECK(id == old + 1);
    CHECK_FALSE(exchange.response(old, port(1), 0, 2000, 0, false));

    exchange.dropRequest();
    CHECK_FALSE(exchange.response(id, port(1), 0, 2000, 0, false));
}

TEST_CASE("Without a receive time there is no delay") {
    PTPPeerDelayExchange exchange;
    const uint16_t id = exchange.request(at(1000));
    const auto answer = exchange.response(id, port(1), 0, 0, 0, false);
    REQUIRE(answer);
    CHECK_FALSE(answer->linkDelayNs);
}
