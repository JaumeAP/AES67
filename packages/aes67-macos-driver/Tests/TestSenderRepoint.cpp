//
// TestSenderRepoint.cpp
// AES67 macOS Driver
//
// Senders that run: one sent to another address without being removed, what one
// begins with, and what a stream says of itself when it cannot have its port.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/StreamManager.h"
#include "support/ConfigFile.h"
#include "support/ManagerFixture.h"
#include "support/PortHolder.h"
#include "support/RingBuffers.h"
#include "support/SdpFixture.h"
#include "support/WaitFor.h"

#include <chrono>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace AES67;
using AES67::TestSupport::ConfigFile;
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;
using AES67::TestSupport::ManagerFixture;
using AES67::TestSupport::PortHolder;
using AES67::TestSupport::waitFor;

namespace {

/// A sender from a port of its own, with the audio running.
struct Sending {
    ManagerFixture mac;
    StreamManager& manager = mac.manager;
    uint16_t port = PortHolder(0).port();
    StreamID id;

    Sending() {
        manager.loadSavedStreams();   // none: what comes next is saved
        manager.setIOActive(true);
        ChannelMapping mapping = createTestMapping(2, 4);
        mapping.routes = {{0, 9}, {1, 5}};
        id = manager.createTxStream("Sender", "239.69.5.1", 5004, 2, mapping, port, 34);
        REQUIRE_FALSE(id.isNull());
        REQUIRE(sends());
    }
    bool sends() const {
        return !PortHolder(port).holds() &&
               manager.getStreamInfo(id)->state == StreamState::Running;
    }
    SDPSession session() const { return manager.getTransmitSessions().front(); }
};

} // namespace

TEST_CASE("A Sender Sent Elsewhere Is The Same Stream") {
    const ConfigFile file("sender-moved");
    Sending sender;
    const SDPSession before = sender.session();
    int added = 0;
    int removed = 0;
    int changed = 0;
    sender.manager.setStreamAddedCallback([&](const StreamInfo&) { ++added; });
    sender.manager.setStreamRemovedCallback([&](const StreamInfo&) { ++removed; });
    sender.manager.setStreamStatusCallback([&](const StreamInfo& info) {
        // With no lock held: it may ask.
        changed += sender.manager.getStreamInfo(info.id)->multicast.ip == "239.69.5.2";
    });

    REQUIRE(sender.manager.repointTransmitStream(sender.id, "239.69.5.2", 5006));
    CHECK(sender.sends());
    CHECK(sender.manager.getStreamCount() == 1);
    CHECK(sender.manager.getSourcePort(sender.id) == sender.port);
    CHECK(sender.manager.getMapping(sender.id)->routes.size() == 2);
    const SDPSession after = sender.session();
    CHECK(after.sessionName == before.sessionName);
    CHECK(after.connectionAddress == "239.69.5.2");
    CHECK(after.port == 5006);
    CHECK(after.dscp == 34);
    // To who has the old description this is a new one of the same session.
    CHECK(after.sessionID == before.sessionID);
    CHECK(after.sessionVersion == before.sessionVersion + 1);
    CHECK(added == 0);
    CHECK(removed == 0);
    CHECK(changed == 1);

    const auto saved = StreamConfigManager().loadConfig();
    REQUIRE(saved->size() == 1);
    CHECK(saved->front().mapping.streamID == sender.id);
    CHECK(saved->front().sdp.connectionAddress == "239.69.5.2");
    CHECK(saved->front().isTransmit);

    // Where it already is there is nothing to do.
    CHECK(sender.manager.repointTransmitStream(sender.id, "239.69.5.2", 5006));
    CHECK(sender.session().sessionVersion == after.sessionVersion);
    CHECK(changed == 1);
}

TEST_CASE("A Sender That Cannot Be Sent There Goes On Where It Was, And In The File") {
    const ConfigFile file("sender-refused");
    Sending sender;
    const std::string saved = file.text();
    std::string why;
    CHECK_FALSE(sender.manager.repointTransmitStream(sender.id, "10.0.0.1", 5004, &why));
    CHECK(why.rfind("Invalid multicast IP: 10.0.0.1", 0) == 0);
    CHECK_FALSE(sender.manager.repointTransmitStream(sender.id, "239.69.5.2", 0, &why));
    CHECK(why == "Invalid port: 0");
    // Which the socket would send to everybody.
    CHECK_FALSE(sender.manager.repointTransmitStream(sender.id, "239.69.5.999", 5004, &why));
    CHECK(why.rfind("Invalid multicast IP: 239.69.5.999", 0) == 0);

    CHECK(sender.sends());
    CHECK(sender.session().connectionAddress == "239.69.5.1");
    CHECK(sender.manager.getStreamInfo(sender.id)->multicast.ip == "239.69.5.1");
    CHECK(file.text() == saved);
}

TEST_CASE("Only A Sender Is Sent Elsewhere") {
    ManagerFixture mac;
    mac.manager.setAutoSave(false);
    const StreamID sink = mac.manager.addStream(createTestSDP("Sink", 5004, 2, 48000));
    REQUIRE_FALSE(sink.isNull());
    std::string why;
    CHECK_FALSE(mac.manager.repointTransmitStream(sink, "239.69.5.2", 5004, &why));
    CHECK(why == "there is no such sender");
    CHECK_FALSE(mac.manager.repointTransmitStream(StreamID::generate(), "239.69.5.2", 5004));
}

TEST_CASE("A Sender Begins With What Is Played Then, And Not With What Was") {
    // Core Audio fills the rings while nobody reads them: 43 ms of old audio,
    // which the sender would be late by from then on.
    for (const bool routed : {false, true}) {
        CAPTURE(routed);
        auto in = makeRings(64);
        auto out = makeRings(2048);
        const std::vector<float> old(2048, 0.5f);
        for (auto& ring : out) ring.write(old.data(), old.size());
        StreamManager manager(in, out);
        manager.setAutoSave(false);
        ChannelMapping mapping = createTestMapping(2, 4);
        if (routed) mapping.routes = {{0, 9}, {1, 5}};
        REQUIRE_FALSE(manager.createTxStream("Sender", "239.69.5.1", 5004, 2, mapping).isNull());
        CHECK(out[5].isFull());

        manager.setIOActive(true);
        CHECK(out[routed ? 9 : 4].isEmpty());
        CHECK(out[5].isEmpty());
        CHECK(out[6].isFull());
        CHECK(out[routed ? 4 : 9].isFull());
    }
}

TEST_CASE("A Sender Takes As Much From One Channel As From The Others") {
    // Core Audio writes a block one channel after the other. A sender that
    // looks in the middle of that has the block of some channels only, and what
    // it took of those then it would be ahead by for ever.
    for (const bool routed : {false, true}) {
        CAPTURE(routed);
        auto in = makeRings(64);
        auto out = makeRings(2048);
        StreamManager manager(in, out);
        manager.setAutoSave(false);
        ChannelMapping mapping = createTestMapping(2, 4);
        if (routed) mapping.routes = {{0, 9}, {1, 5}};
        manager.setIOActive(true);
        const StreamID id = manager.createTxStream("Sender", "239.69.5.1", 5004, 2, mapping);
        REQUIRE_FALSE(id.isNull());
        REQUIRE(manager.getStreamInfo(id)->state == StreamState::Running);

        // Two packets, of one channel only. Nothing is taken of them, and when
        // the other goes on without they are dropped, both at once: what is
        // left there would be a delay between the two for as long as it sends.
        const std::vector<float> block(96, 0.5f);
        auto& first = out[routed ? 9 : 4];
        first.write(block.data(), block.size());
        size_t between = 0;
        CHECK(waitFor([&] {
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(20);
            size_t held = first.available();
            while (held != 0 && std::chrono::steady_clock::now() < end) {
                if (held != block.size()) between = held;
                held = first.available();
            }
            return held == 0;
        }, std::chrono::seconds(5)));
        CHECK(between == 0);

        // In step again, they are sent as before.
        first.write(block.data(), block.size());
        out[5].write(block.data(), block.size());
        CHECK(waitFor([&] { return first.isEmpty() && out[5].isEmpty(); },
                      std::chrono::seconds(5)));
    }
}

TEST_CASE("A Stream That Cannot Start Says So Until Audio Starts Again") {
    ManagerFixture mac;
    mac.manager.setAutoSave(false);
    auto other = std::make_unique<PortHolder>(0);
    REQUIRE(other->holds());
    const uint16_t port = other->port();

    // With audio running it is refused, and its channels are free again.
    mac.manager.setIOActive(true);
    std::string why;
    CHECK(mac.manager.createTxStream("Sender", "239.69.5.1", 5004, 2, createTestMapping(2, 0),
                                     port, -1, &why).isNull());
    CHECK(why == "it could not open its socket");
    CHECK(mac.manager.getAvailableChannelCount() == 128);
    mac.manager.setIOActive(false);

    // Without, there was nothing to refuse it for yet.
    const StreamID id = mac.manager.createTxStream("Sender", "239.69.5.1", 5004, 2,
                                                   createTestMapping(2, 0), port);
    REQUIRE_FALSE(id.isNull());
    const auto state = [&] { return mac.manager.getStreamInfo(id)->state; };
    CHECK(state() == StreamState::Idle);
    mac.manager.setIOActive(true);
    CHECK(state() == StreamState::Failed);

    other.reset();
    mac.manager.setIOActive(false);
    CHECK(state() == StreamState::Idle);
    mac.manager.setIOActive(true);
    CHECK(state() == StreamState::Running);
}

TEST_CASE("Whoever Adds A Stream Is Told Why It Was Refused") {
    ManagerFixture mac;
    mac.manager.setAutoSave(false);
    std::string why;
    CHECK(mac.manager.addStream(createTestSDP("Fast", 5004, 2, 96000), &why).isNull());
    CHECK(why.rfind("Sample rate mismatch", 0) == 0);

    REQUIRE_FALSE(mac.manager.addStream(createTestSDP("First", 5004, 2, 48000),
                                        createTestMapping(2, 0)).isNull());
    const std::string taken = "its device channels are taken or do not exist";
    CHECK(mac.manager.addStream(createTestSDP("Second", 5004, 2, 48000), createTestMapping(2, 1),
                                &why).isNull());
    CHECK(why == taken);
    why.clear();
    CHECK(mac.manager.createTxStream("Sender", "239.69.5.1", 5004, 2, createTestMapping(2, 1), 0,
                                     -1, &why).isNull());
    CHECK(why == taken);
    CHECK(mac.manager.getStreamCount() == 1);
}
