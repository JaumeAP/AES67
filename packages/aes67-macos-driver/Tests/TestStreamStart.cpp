//
// TestStreamStart.cpp
// AES67 macOS Driver
//
// A receiver, a sender or a clock that runs out of memory while it starts, at
// every point where that can happen: it says that it did not start, leaves no
// socket and no thread, and starts the next time. This suite has an operator new of
// its own, that fails when it is told to.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPArbitrator.h"
#include "NetworkEngine/RTP/RTPReceiver.h"
#include "NetworkEngine/RTP/RTPTransmitter.h"
#include "Tests/support/PortHolder.h"
#include "Tests/support/RingBuffers.h"
#include "support/SdpFixture.h"

#include <cstdint>
#include <cstdlib>
#include <new>
#include <string>

using namespace AES67;
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;
using AES67::TestSupport::PortHolder;

namespace {

/// How many allocations of this thread succeed before one fails. Below zero,
/// all of them do.
thread_local int allocationsLeft = -1;

void* allocate(std::size_t size) {
    if (allocationsLeft >= 0 && --allocationsLeft < 0) throw std::bad_alloc();
    void* memory = std::malloc(size == 0 ? 1 : size);
    if (memory == nullptr) throw std::bad_alloc();
    return memory;
}

} // namespace

void* operator new(std::size_t size) { return allocate(size); }
void* operator new[](std::size_t size) { return allocate(size); }
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete[](void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
void operator delete[](void* memory, std::size_t) noexcept { std::free(memory); }

namespace {

bool isTaken(uint16_t port) { return !PortHolder(port).holds(); }

/// Starts `engine`, which takes `port`, with each allocation failing in turn.
/// How many of them there are.
template <typename Engine>
int failEachAllocation(Engine& engine, uint16_t port) {
    for (int before = 0;; ++before) {
        CAPTURE(before);
        allocationsLeft = before;
        const bool started = engine.start();
        const bool failed = allocationsLeft < 0;
        allocationsLeft = -1;
        CHECK(started == !failed);
        CHECK(engine.isRunning() == started);
        CHECK(isTaken(port) == started);
        engine.stop();
        CHECK_FALSE(isTaken(port));
        if (!failed) return before;
        if (before > 1000) return -1;
    }
}

} // namespace

TEST_CASE("A Receiver That Cannot Start Leaves Nothing Behind") {
    SDPSession sdp = createTestSDP("Receiver", 5004, 2, 48000);
    sdp.connectionAddress = "239.69.8.1";
    sdp.port = PortHolder(0).port();
    auto rings = makeRings(64);
    RTPReceiver receiver(sdp, createTestMapping(2, 0), rings, 0, "127.0.0.1");
    if (!receiver.start()) {
        MESSAGE("SKIP: no multicast group can be joined here");
        return;
    }
    receiver.stop();
    // What it works out before its threads, and then each of the two.
    CHECK(failEachAllocation(receiver, sdp.port) >= 3);
}

TEST_CASE("A Sender That Cannot Start Leaves Nothing Behind") {
    const SDPSession sdp = createTestSDP("Sender", 5004, 2, 48000);
    const uint16_t port = PortHolder(0).port();
    auto rings = makeRings(64);
    RTPTransmitter sender(sdp, createTestMapping(2, 0), rings, "127.0.0.1", port);
    REQUIRE(sender.start());
    sender.stop();
    CHECK(failEachAllocation(sender, port) >= 2);
}

TEST_CASE("A Clock That Can Be Master And Cannot Start Leaves Nothing Behind") {
    PTPArbitratorConfig config;
    config.interfaceName = "lo0";
    config.clockSourceKind = PTPClockSourceKind::Internal;
    config.masterConfig.eventPort = config.slaveConfig.eventPort = 20351;
    config.masterConfig.generalPort = config.slaveConfig.generalPort = 20352;
    PTPArbitrator arbitrator(config);
    REQUIRE(arbitrator.start());
    arbitrator.stop();
    // The two threads of the master, and its own.
    CHECK(failEachAllocation(arbitrator, config.masterConfig.eventPort) >= 3);
}
