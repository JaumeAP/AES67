//
// TestGrandmaster.cpp
// AES67 Linux PTP daemon
//
// What the port sends, when, and what it answers, on a network and a clock
// that are not there: Tests/support/FakeTransport.h.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Grandmaster.h"
#include "support/FakeTransport.h"

#include <cstdlib>
#include <string>

using namespace AES67;
using namespace AES67::LinuxPtpd;
using namespace AES67::LinuxPtpd::Tests;
using Channel = PtpTransport::Channel;

namespace {

const PTPClockIdentity kSlave = PTPClockIdentity::fromMAC(
    std::array<uint8_t, 6>{0x02, 0x00, 0x00, 0x00, 0x00, 0x99}.data());

struct Bench {
    explicit Bench(const GrandmasterConfig& config = {})
        : net(clock), port(net, clock, config) {}

    FakeClock clock;
    FakeTransport net;
    Grandmaster port;
    std::string error;
    bool running = true;

    static Grandmaster::TimePoint at(int64_t ms) {
        return Grandmaster::TimePoint{} + std::chrono::hours(1) + std::chrono::milliseconds(ms);
    }

    bool start() { return port.start(at(net.nowMs), error); }

    void run(int64_t ms) {
        for (int64_t i = 0; i < ms && running; ++i) {
            ++net.nowMs;
            clock.nowNs += 1000000;
            running = port.tick(at(net.nowMs), error);
        }
    }
};

/// A Delay_Req, or a Pdelay_Req, of a slave.
std::vector<uint8_t> request(PTPMessageType type, uint16_t sequence, uint8_t minorVersion = 0) {
    std::vector<uint8_t> message(type == PTPMessageType::Delay_Req ? 44 : 54, 0);
    message[0] = static_cast<uint8_t>(type);
    message[1] = static_cast<uint8_t>((minorVersion << 4) | 2);
    message[3] = static_cast<uint8_t>(message.size());
    std::memcpy(message.data() + 20, kSlave.id.data(), 8);
    message[29] = 1;
    message[30] = static_cast<uint8_t>(sequence >> 8);
    message[31] = static_cast<uint8_t>(sequence);
    return message;
}

}  // namespace

TEST_CASE("Every Sync has the Follow_Up of its own departure, before the next Sync") {
    for (const int64_t delay : {0, 3, 60, 150}) {
        Bench bench;
        bench.net.stampDelayMs = delay;
        INFO("the stamp takes ms ", delay);
        REQUIRE(bench.start());
        bench.run(10000);
        CHECK(bench.net.count(PTPMessageType::Sync) >= 50);
        CHECK(bench.port.counters().syncsWithoutFollowUp == 0);

        const FakeTransport::Sent* sync = nullptr;
        for (const FakeTransport::Sent& message : bench.net.sent) {
            if (message.is(PTPMessageType::Sync)) {
                CHECK(sync == nullptr);
                sync = &message;
            } else if (message.is(PTPMessageType::Follow_Up)) {
                REQUIRE(sync != nullptr);
                CHECK(message.header.sequenceId == sync->header.sequenceId);
                // When it left, in the clock's time: the clock was 1000 s at 0.
                CHECK(timestampOf(message.bytes) ==
                      1000000000000ULL + static_cast<uint64_t>(sync->atMs) * 1000000ULL);
                sync = nullptr;
            }
        }
    }
}

TEST_CASE("The rate is kept while stamps come within the interval") {
    Bench bench;
    REQUIRE(bench.start());
    bench.run(9990);  // short of the ones due at 10 s
    // 8 a second and 1 a second.
    CHECK(bench.net.count(PTPMessageType::Sync) == 80);
    CHECK(bench.net.count(PTPMessageType::Announce) == 10);
}

TEST_CASE("A stamp that is too late is not the next Sync's") {
    Bench bench;
    bench.net.stampDelayMs = 230;  // longer than the 200 ms that are waited
    REQUIRE(bench.start());
    bench.run(5000);
    CHECK(bench.net.count(PTPMessageType::Follow_Up) == 0);
    CHECK(bench.port.counters().syncsWithoutFollowUp >= 20);
}

TEST_CASE("Without a stamp there is no Follow_Up, and the slaves are still answered") {
    Bench bench;
    bench.net.stamps = false;
    REQUIRE(bench.start());
    bench.run(100);
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 7));
    bench.run(2);
    CHECK(bench.net.count(PTPMessageType::Delay_Resp) == 1);
    bench.run(3000);
    CHECK(bench.net.count(PTPMessageType::Follow_Up) == 0);
    CHECK(bench.net.count(PTPMessageType::Announce) == 4);
}

TEST_CASE("A Delay_Resp says when the request arrived") {
    Bench bench;
    REQUIRE(bench.start());
    bench.run(500);
    const uint64_t arrived = bench.clock.nowNs;
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 0x1234));
    bench.run(5);
    const FakeTransport::Sent* response = bench.net.last(PTPMessageType::Delay_Resp);
    REQUIRE(response != nullptr);
    CHECK(response->header.sequenceId == 0x1234);
    CHECK(timestampOf(response->bytes) == arrived);
    CHECK(std::memcmp(response->bytes.data() + 44, kSlave.id.data(), 8) == 0);
}

TEST_CASE("Latencies move the stamps to the wire") {
    // sec 7.3.4.2: egressTimestamp = measured + egressLatency,
    // ingressTimestamp = measured - ingressLatency.
    GrandmasterConfig config;
    config.ingressLatencyNs = 265;
    config.egressLatencyNs = 40;
    Bench bench(config);
    REQUIRE(bench.start());
    bench.run(500);
    const uint64_t arrived = bench.clock.nowNs;
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1));
    bench.run(5);
    CHECK(timestampOf(bench.net.last(PTPMessageType::Delay_Resp)->bytes) == arrived - 265);

    const FakeTransport::Sent* followUp = bench.net.last(PTPMessageType::Follow_Up);
    CHECK(timestampOf(followUp->bytes) % 1000000 == 40);
}

TEST_CASE("A request the hardware did not stamp is not answered with another clock") {
    // linuxptp 4 sends PTP 2.1, which the PHY of a Compute Module 5 does not
    // recognise.
    Bench bench;
    REQUIRE(bench.start());
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1, 1));
    bench.run(10);
    CHECK(bench.net.count(PTPMessageType::Delay_Resp) == 0);
    CHECK(bench.port.counters().unstampedRequests == 1);

    // With hardware that stamps it, or with the kernel doing so, it is.
    Bench kernel;
    kernel.net.hardware = false;
    REQUIRE(kernel.start());
    kernel.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1, 1));
    kernel.run(10);
    CHECK(kernel.net.count(PTPMessageType::Delay_Resp) == 1);
}

TEST_CASE("What is sent is PTP 2.0") {
    Bench bench;
    REQUIRE(bench.start());
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1));
    bench.run(2000);
    for (const FakeTransport::Sent& message : bench.net.sent) CHECK(message.bytes[1] == 0x02);
}

TEST_CASE("Peer delay is not answered, and is counted") {
    Bench bench;
    REQUIRE(bench.start());
    bench.net.deliver(Channel::Event, request(PTPMessageType::Pdelay_Req, 1));
    bench.run(10);
    CHECK(bench.port.counters().peerDelayRequests == 1);
    CHECK(bench.net.count(PTPMessageType::Pdelay_Resp) == 0);
    CHECK(bench.net.count(PTPMessageType::Delay_Resp) == 0);
}

TEST_CASE("The clock is read once, to see that it stamps the packets, and not again") {
    // A reading takes 2 ms on a Compute Module 5 and can lose an edge.
    Bench bench;
    REQUIRE(bench.start());
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1));
    bench.run(60000);
    CHECK(bench.clock.reads == 1);
    // sec 13.5.2.1: zero, or an estimate within a second.
    CHECK(timestampOf(bench.net.last(PTPMessageType::Announce)->bytes) == 0);
}

TEST_CASE("A clock that does not stamp the packets stops the daemon") {
    for (const int64_t offset : {5000000000LL, -5000000000LL}) {
        Bench bench;
        bench.net.stampOffsetNs = offset;
        REQUIRE(bench.start());
        bench.run(1000);
        CHECK_FALSE(bench.running);
        CHECK(bench.error.find("not the clock that stamps") != std::string::npos);
        CHECK(bench.net.count(PTPMessageType::Follow_Up) == 0);
    }
}
