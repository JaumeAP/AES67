//
// TestChannelMapper.cpp
// AES67 macOS Driver - Build #4
// Unit tests for Stream-to-Channel Mapper
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamChannelMapper.h"
#include <iostream>
#include <cassert>
#include <algorithm>

// assert() expands to nothing under NDEBUG, and NDEBUG is exactly how these
// tests get built: the Release configuration the local gate uses compiles with
// -O3 -DNDEBUG. Every check in this file silently vanished and the binary
// exited 0 no matter what the code did. AES67_CHECK throws instead, which
// main() already catches and turns into a non-zero exit.

namespace AES67 {
namespace Tests {

TEST_CASE("Basic Mapping") {
    std::cout << "Test: Basic Channel Mapping... ";

    StreamChannelMapper mapper;
    StreamID stream1 = StreamID::generate();

    // Create 8-channel mapping
    auto mapping = mapper.createDefaultMapping(stream1, "Test Stream 1", 8);
    CHECK(mapping.has_value());
    CHECK(mapping->deviceChannelStart == 0);
    CHECK(mapping->deviceChannelCount == 8);
    CHECK(mapping->streamChannelCount == 8);

    // Add to mapper
    bool added = mapper.addMapping(*mapping);
    CHECK(added);

    // Verify retrieval
    auto retrieved = mapper.getMapping(stream1);
    CHECK(retrieved.has_value());
    CHECK(retrieved->streamName == "Test Stream 1");

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Multiple Streams") {
    std::cout << "Test: Multiple Stream Mapping... ";

    StreamChannelMapper mapper;

    // Add 8-channel stream
    StreamID stream1 = StreamID::generate();
    auto mapping1 = mapper.createDefaultMapping(stream1, "Stream 1", 8);
    CHECK(mapping1.has_value());
    CHECK(mapping1->deviceChannelStart == 0);
    mapper.addMapping(*mapping1);

    // Add another 8-channel stream
    StreamID stream2 = StreamID::generate();
    auto mapping2 = mapper.createDefaultMapping(stream2, "Stream 2", 8);
    CHECK(mapping2.has_value());
    CHECK(mapping2->deviceChannelStart == 8);  // Should start after first stream
    mapper.addMapping(*mapping2);

    // Add 16-channel stream
    StreamID stream3 = StreamID::generate();
    auto mapping3 = mapper.createDefaultMapping(stream3, "Stream 3", 16);
    CHECK(mapping3.has_value());
    CHECK(mapping3->deviceChannelStart == 16);
    mapper.addMapping(*mapping3);

    // Verify all mappings
    auto allMappings = mapper.getAllMappings();
    CHECK(allMappings.size() == 3);

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Channel Exhaustion") {
    std::cout << "Test: Channel Exhaustion Handling... ";

    StreamChannelMapper mapper;

    // Fill most channels (120 out of 128)
    StreamID stream1 = StreamID::generate();
    auto mapping1 = mapper.createDefaultMapping(stream1, "Big Stream", 120);
    CHECK(mapping1.has_value());
    mapper.addMapping(*mapping1);

    // Try to add 16 channels (should fail - not enough space)
    StreamID stream2 = StreamID::generate();
    auto mapping2 = mapper.createDefaultMapping(stream2, "Too Big", 16);
    CHECK(!mapping2.has_value());  // Should fail

    // Add 8 channels (should succeed)
    StreamID stream3 = StreamID::generate();
    auto mapping3 = mapper.createDefaultMapping(stream3, "Fits", 8);
    CHECK(mapping3.has_value());
    CHECK(mapping3->deviceChannelStart == 120);

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Custom Channel Mapping") {
    std::cout << "Test: Custom Channel Routing... ";

    StreamChannelMapper mapper;
    StreamID streamID = StreamID::generate();

    ChannelMapping mapping;
    mapping.streamID = streamID;
    mapping.streamName = "Custom Routing";
    mapping.streamChannelCount = 8;
    mapping.deviceChannelStart = 10;
    mapping.deviceChannelCount = 8;

    // Routed one by one rather than taken as a block, which is what a
    // controller setting a grid does.
    for (uint16_t channel = 0; channel < 8; ++channel) {
        mapping.routes.push_back({channel, static_cast<uint16_t>(10 + channel)});
    }

    bool added = mapper.addMapping(mapping);
    CHECK(added);

    auto retrieved = mapper.getMapping(streamID);
    CHECK(retrieved.has_value());
    CHECK(retrieved->deviceChannelStart == 10);

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Mapping Removal") {
    std::cout << "Test: Mapping Removal... ";

    StreamChannelMapper mapper;

    // Add three streams — must addMapping before next createDefaultMapping
    // so the mapper knows which channels are already taken
    StreamID stream1 = StreamID::generate();
    StreamID stream2 = StreamID::generate();
    StreamID stream3 = StreamID::generate();

    auto m1 = mapper.createDefaultMapping(stream1, "Stream 1", 16);
    mapper.addMapping(*m1);

    auto m2 = mapper.createDefaultMapping(stream2, "Stream 2", 16);
    mapper.addMapping(*m2);

    auto m3 = mapper.createDefaultMapping(stream3, "Stream 3", 16);
    mapper.addMapping(*m3);

    CHECK(mapper.getAllMappings().size() == 3);

    // Remove middle stream
    bool removed = mapper.removeMapping(stream2);
    CHECK(removed);
    CHECK(mapper.getAllMappings().size() == 2);

    // Verify channels 16-31 are now available
    auto unassigned = mapper.getUnassignedDeviceChannels();
    CHECK(std::find(unassigned.begin(), unassigned.end(), 16) != unassigned.end());

    // Should be able to add new stream in freed space
    StreamID stream4 = StreamID::generate();
    auto m4 = mapper.createDefaultMapping(stream4, "Stream 4", 16);
    CHECK(m4.has_value());
    CHECK(m4->deviceChannelStart == 16);  // Reuses freed space

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Mapping Validation") {
    std::cout << "Test: Mapping Validation... ";

    StreamChannelMapper mapper;

    ChannelMapping invalid;
    invalid.streamID = StreamID::generate();
    invalid.streamName = "Invalid";
    invalid.streamChannelCount = 8;
    invalid.deviceChannelStart = 125;  // Would extend to channel 132 (>127)
    invalid.deviceChannelCount = 8;

    std::string error;
    bool valid = mapper.validateMapping(invalid, &error);
    CHECK(!valid);
    CHECK(!error.empty());

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Mapping Overlap") {
    std::cout << "Test: Overlap Detection... ";

    StreamChannelMapper mapper;

    // Add first stream at channels 10-17
    StreamID stream1 = StreamID::generate();
    ChannelMapping mapping1;
    mapping1.streamID = stream1;
    mapping1.streamName = "Stream 1";
    mapping1.streamChannelCount = 8;
    mapping1.deviceChannelStart = 10;
    mapping1.deviceChannelCount = 8;

    bool added1 = mapper.addMapping(mapping1);
    CHECK(added1);

    // Try to add overlapping stream at channels 15-22 (should fail)
    StreamID stream2 = StreamID::generate();
    ChannelMapping mapping2;
    mapping2.streamID = stream2;
    mapping2.streamName = "Stream 2";
    mapping2.streamChannelCount = 8;
    mapping2.deviceChannelStart = 15;  // Overlaps with stream1
    mapping2.deviceChannelCount = 8;

    bool added2 = mapper.addMapping(mapping2);
    CHECK(!added2);  // Should be rejected

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Get Unassigned Channels") {
    std::cout << "Test: Unassigned Channels Query... ";

    StreamChannelMapper mapper;

    // Initially all 128 channels should be unassigned
    auto unassigned = mapper.getUnassignedDeviceChannels();
    CHECK(unassigned.size() == 128);

    // Add stream at channels 0-7
    StreamID stream1 = StreamID::generate();
    auto m1 = mapper.createDefaultMapping(stream1, "Stream 1", 8);
    mapper.addMapping(*m1);

    // Now 120 channels should be unassigned
    unassigned = mapper.getUnassignedDeviceChannels();
    CHECK(unassigned.size() == 120);

    // Verify channels 0-7 are NOT in unassigned list
    for (int ch = 0; ch < 8; ch++) {
        CHECK(std::find(unassigned.begin(), unassigned.end(), ch) == unassigned.end());
    }

    // Verify channels 8-127 ARE in unassigned list
    for (int ch = 8; ch < 128; ch++) {
        CHECK(std::find(unassigned.begin(), unassigned.end(), ch) != unassigned.end());
    }

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Riedel Scenario") {
    std::cout << "Test: Riedel Artist Scenario (8x8-channel streams)... ";

    StreamChannelMapper mapper;

    // Simulate 8 Riedel Artist streams, each with 8 channels
    std::vector<StreamID> streams;
    for (int i = 0; i < 8; i++) {
        StreamID streamID = StreamID::generate();
        streams.push_back(streamID);

        std::string name = "Riedel Panel " + std::to_string(i + 1);
        auto mapping = mapper.createDefaultMapping(streamID, name, 8);
        CHECK(mapping.has_value());
        CHECK(mapping->deviceChannelStart == i * 8);

        bool added = mapper.addMapping(*mapping);
        CHECK(added);
    }

    // All 64 channels should be assigned
    auto unassigned = mapper.getUnassignedDeviceChannels();
    CHECK(unassigned.size() == 64);  // 128 - 64 = 64 remaining

    // Verify all streams are active
    CHECK(mapper.getAllMappings().size() == 8);

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Large Scale Scenario") {
    std::cout << "Test: Large Scale Scenario (16x8-channel streams)... ";

    StreamChannelMapper mapper;

    // Add 16 streams of 8 channels each (full 128 channels)
    for (int i = 0; i < 16; i++) {
        StreamID streamID = StreamID::generate();
        std::string name = "Stream " + std::to_string(i + 1);

        auto mapping = mapper.createDefaultMapping(streamID, name, 8);
        CHECK(mapping.has_value());

        bool added = mapper.addMapping(*mapping);
        CHECK(added);
    }

    // All channels should be assigned
    auto unassigned = mapper.getUnassignedDeviceChannels();
    CHECK(unassigned.empty());

    // No more streams should fit
    StreamID extraStream = StreamID::generate();
    auto extraMapping = mapper.createDefaultMapping(extraStream, "Extra", 1);
    CHECK(!extraMapping.has_value());

    std::cout << "✓ PASSED\n";
}

TEST_CASE("JSON Round Trip") {
    std::cout << "Test: JSON Export/Import Round Trip... ";

    StreamChannelMapper mapper;

    StreamID stream1 = StreamID::generate();
    auto mapping1 = mapper.createDefaultMapping(stream1, "Stream 1", 8);
    CHECK(mapping1.has_value());
    mapper.addMapping(*mapping1);

    StreamID stream2 = StreamID::generate();
    auto mapping2 = mapper.createDefaultMapping(stream2, "Stream 2", 16);
    CHECK(mapping2.has_value());
    mapper.addMapping(*mapping2);

    std::string json = mapper.toJSON();

    StreamChannelMapper reloaded;
    bool parsed = reloaded.fromJSON(json);
    CHECK(parsed);

    auto allMappings = reloaded.getAllMappings();
    CHECK(allMappings.size() == 2);

    auto restored1 = reloaded.getMapping(stream1);
    CHECK(restored1.has_value());
    CHECK(restored1->streamName == "Stream 1");
    CHECK(restored1->streamChannelCount == 8);
    CHECK(restored1->deviceChannelStart == 0);
    CHECK(restored1->deviceChannelCount == 8);

    auto restored2 = reloaded.getMapping(stream2);
    CHECK(restored2.has_value());
    CHECK(restored2->streamName == "Stream 2");
    CHECK(restored2->streamChannelCount == 16);
    CHECK(restored2->deviceChannelStart == 8);
    CHECK(restored2->deviceChannelCount == 16);

    std::cout << "✓ PASSED\n";
}

TEST_CASE("A name with quotes, braces and a backslash survives the mapper's JSON") {
    StreamChannelMapper mapper;
    const std::string name = "5\" Mix {A} \\ B}";
    const StreamID id = StreamID::generate();
    auto mapping = mapper.createDefaultMapping(id, name, 2);
    REQUIRE(mapping.has_value());
    mapper.addMapping(*mapping);

    StreamChannelMapper reloaded;
    REQUIRE(reloaded.fromJSON(mapper.toJSON()));
    const auto restored = reloaded.getMapping(id);
    REQUIRE(restored.has_value());
    CHECK(restored->streamName == name);
    CHECK(restored->deviceChannelCount == 2);
}

TEST_CASE("JSON Import Clears Existing") {
    std::cout << "Test: JSON Import Clears Existing Mappings... ";

    StreamChannelMapper mapper;
    StreamID stream1 = StreamID::generate();
    auto mapping1 = mapper.createDefaultMapping(stream1, "Stale Stream", 8);
    CHECK(mapping1.has_value());
    mapper.addMapping(*mapping1);
    CHECK(mapper.getAllMappings().size() == 1);

    bool parsed = mapper.fromJSON("{\n  \"mappings\": [\n  ]\n}");
    CHECK(parsed);
    CHECK(mapper.getAllMappings().empty());

    std::cout << "✓ PASSED\n";
}

// ============================================================================
// Usable channel cap (the main window's channel-count selector) and the
// AES67 per-flow channel limit.
// ============================================================================

TEST_CASE("Usable Channel Count Caps Auto Assignment") {
    std::cout << "Test: usable channel cap limits auto-assignment... ";

    StreamChannelMapper mapper;
    // Default is the full device width — the behavior before the setting existed.
    CHECK(mapper.getUsableChannelCount() == StreamChannelMapper::kMaxDeviceChannels);

    mapper.setUsableChannelCount(16);
    CHECK(mapper.getUsableChannelCount() == 16);

    SDPSession sdp;
    sdp.sessionName = "8ch";
    sdp.numChannels = 8;

    // Two 8-channel streams fit exactly within 16.
    auto first = mapper.createDefaultMapping(sdp);
    CHECK(first.has_value());
    CHECK(first->deviceChannelStart == 0);
    CHECK(mapper.addMapping(*first));

    auto second = mapper.createDefaultMapping(sdp);
    CHECK(second.has_value());
    CHECK(second->deviceChannelStart == 8);
    CHECK(mapper.addMapping(*second));

    // A third must fail: channels 16..127 exist on the device but are above
    // the cap, so the mapper must not hand them out.
    auto third = mapper.createDefaultMapping(sdp);
    CHECK(!third.has_value());

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Usable Channel Count Never Exceeds Capacity") {
    std::cout << "Test: usable channel cap clamps to device capacity... ";

    StreamChannelMapper mapper;
    // Asking for more than the fixed RT buffer capacity must clamp, not
    // let the mapper hand out channels that have no buffer behind them.
    mapper.setUsableChannelCount(4096);
    CHECK(mapper.getUsableChannelCount() == StreamChannelMapper::kMaxDeviceChannels);

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Max Channels Per Flow Is The Transport Ceiling") {
    std::cout << "Test: per-flow channel ceiling is 64 (RAVENNA / ST 2110-30 Level C)... ";

    // The widest flow the RTP path carries. The AES67 and Dante profiles
    // cap theirs at 8 through CompatibilityProfile::maxChannelsPerFlow, and
    // the byte budget (PacketBudget) decides what fits at a packet time;
    // StreamManager::createTxStreamFlows() takes the smallest of the three.
    static_assert(StreamChannelMapper::kMaxChannelsPerFlow == 64,
                  "the RTP path carries flows of up to 64 channels");
    static_assert(StreamChannelMapper::kMaxChannelsPerFlow <= StreamChannelMapper::kMaxDeviceChannels,
                  "a flow cannot be wider than the device");

    std::cout << "✓ PASSED\n";
}


TEST_CASE("One stream channel can feed several device channels") {
    // IS-08 keys its map by the OUTPUT channel, and a source feeding more
    // than one of them -- one mono talkback into every monitor -- is an
    // ordinary thing to ask for. An array indexed by stream channel could not
    // say it, which is why the routes are a list.
    StreamChannelMapper mapper;
    const StreamID streamID = StreamID::generate();

    ChannelMapping mapping;
    mapping.streamID = streamID;
    mapping.streamName = "Talkback";
    mapping.streamChannelCount = 1;
    mapping.deviceChannelStart = 0;
    mapping.deviceChannelCount = 1;
    mapping.routes = {{0, 4}, {0, 5}, {0, 6}};

    std::string why;
    CHECK(mapper.validateMapping(mapping, &why));
    CHECK(mapper.addMapping(mapping));

    // Every one of them is this stream's, and nothing else may take them.
    for (int deviceChannel : {4, 5, 6}) {
        CHECK(mapping.containsDeviceChannel(deviceChannel));
        const auto owner = mapper.getStreamForDeviceChannel(deviceChannel);
        CHECK(owner.has_value());
        CHECK(*owner == streamID);
    }
    CHECK(mapping.deviceChannels() == std::vector<int>{4, 5, 6});
}

TEST_CASE("Two sources on one device channel is refused") {
    // Not a mix: a fault. The device would carry whichever wrote last.
    StreamChannelMapper mapper;

    ChannelMapping mapping;
    mapping.streamID = StreamID::generate();
    mapping.streamName = "Confused";
    mapping.streamChannelCount = 2;
    mapping.deviceChannelStart = 0;
    mapping.deviceChannelCount = 2;
    mapping.routes = {{0, 3}, {1, 3}};

    std::string why;
    CHECK_FALSE(mapper.validateMapping(mapping, &why));
    CHECK(why.find("device channel 3") != std::string::npos);

    // And a route that names a channel neither end has.
    mapping.routes = {{7, 3}};
    CHECK_FALSE(mapper.validateMapping(mapping, &why));
    mapping.routes = {{0, 200}};
    CHECK_FALSE(mapper.validateMapping(mapping, &why));
}

TEST_CASE("A stream with no route for a channel does not carry it") {
    ChannelMapping mapping;
    mapping.streamID = StreamID::generate();
    mapping.streamChannelCount = 4;
    mapping.deviceChannelStart = 0;
    mapping.deviceChannelCount = 4;
    // Only the second channel goes anywhere.
    mapping.routes = {{1, 9}};

    CHECK(mapping.isValid());
    CHECK(mapping.deviceChannels() == std::vector<int>{9});
    CHECK_FALSE(mapping.containsDeviceChannel(0));
    CHECK(mapping.containsDeviceChannel(9));

    // And with no routes at all it is the block it was given, in order.
    mapping.routes.clear();
    CHECK(mapping.deviceChannels() == std::vector<int>{0, 1, 2, 3});
}

TEST_CASE("A routed mapping cannot take a device channel another stream owns") {
    // Overlap detection walked the sequential block while ownership was
    // recorded against the routes, so for a routed mapping the two were
    // different sets: a mapping whose block was free passed the check and then
    // claimed routed channels another stream already owned. Two RTPReceiver
    // threads on one SPSCRingBuffer, whose contract is a single producer.
    StreamChannelMapper mapper;

    ChannelMapping first;
    first.streamID = StreamID::generate();
    first.streamName = "First";
    first.streamChannelCount = 2;
    first.deviceChannelStart = 0;
    first.deviceChannelCount = 2;
    REQUIRE(mapper.addMapping(first));

    // A free block of its own, but its routes point back into the first
    // stream's channels.
    ChannelMapping second;
    second.streamID = StreamID::generate();
    second.streamName = "Second";
    second.streamChannelCount = 2;
    second.deviceChannelStart = 2;
    second.deviceChannelCount = 2;
    second.routes = {{0, 0}};

    CHECK_FALSE(mapper.addMapping(second));
    // And the first stream still owns what it was given.
    CHECK(mapper.getStreamForDeviceChannel(0) == first.streamID);
}

TEST_CASE("mappingFitsDevice checks the block the two RTP classes actually read") {
    // In the no-routes case both carry deviceChannelStart + sdp_.numChannels
    // (the stream's own width), never deviceChannelCount. A mapping whose
    // declared deviceChannelCount is larger than the stream, but whose
    // start-plus-stream-width still fits, is one those two would apply
    // correctly -- and this used to reject it.
    ChannelMapping generous;
    generous.deviceChannelStart = 100;
    generous.deviceChannelCount = 28; // would end at 128 if read
    // routes left empty: the block case.

    // A two-channel stream only reaches 100 + 2 = 102, well inside 128.
    CHECK(mappingFitsDevice(generous, /*streamChannelCount=*/2));

    // The stream's own width is still the boundary that matters: one that
    // does not fit is still refused.
    ChannelMapping tooWide;
    tooWide.deviceChannelStart = 120;
    CHECK_FALSE(mappingFitsDevice(tooWide, /*streamChannelCount=*/16));
    CHECK(mappingFitsDevice(tooWide, /*streamChannelCount=*/8));
}

TEST_CASE("mappingFitsDevice still checks every route by itself") {
    ChannelMapping routed;
    routed.routes = {{0, 0}, {1, 127}};
    CHECK(mappingFitsDevice(routed, /*streamChannelCount=*/2));

    ChannelMapping deviceOutOfRange;
    deviceOutOfRange.routes = {{0, 128}};
    CHECK_FALSE(mappingFitsDevice(deviceOutOfRange, /*streamChannelCount=*/1));

    ChannelMapping streamOutOfRange;
    streamOutOfRange.routes = {{5, 0}};
    CHECK_FALSE(mappingFitsDevice(streamOutOfRange, /*streamChannelCount=*/2));
}

TEST_CASE("carriedRoutes names what a stream writes, and nothing that is not there") {
    using Routes = std::vector<ChannelRoute>;
    ChannelMapping block;
    block.deviceChannelStart = 126;
    block.deviceChannelCount = 1;   // the stream's own width counts
    CHECK(carriedRoutes(block, 2) == Routes{{0, 126}, {1, 127}});
    CHECK(carriedRoutes(block, 3).empty());

    ChannelMapping routed = block;
    routed.routes = {{1, 5}, {0, 9}, {0, 128}, {2, 7}, {1, 127}, {0, 3}};
    // In stream order, and as listed within one stream channel.
    CHECK(carriedRoutes(routed, 2) == Routes{{0, 9}, {0, 3}, {1, 5}, {1, 127}});

    routed.routes = {{2, 7}, {0, 128}};
    CHECK(carriedRoutes(routed, 2).empty());
}

TEST_CASE("deviceChannelsRead names one source for each channel, or none") {
    using Sources = std::vector<std::optional<size_t>>;
    ChannelMapping block;
    block.deviceChannelStart = 126;
    block.deviceChannelCount = 1;
    CHECK(deviceChannelsRead(block, 2) == Sources{126, 127});
    CHECK(deviceChannelsRead(block, 3) == Sources(3));   // silence, all of it

    // The first of two routes, none for a channel without any, and none that
    // names what one of the two does not have.
    ChannelMapping routed = block;
    routed.routes = {{3, 128}, {0, 9}, {2, 5}, {0, 7}, {3, 6}, {4, 8}};
    CHECK(deviceChannelsRead(routed, 4) == Sources{9, std::nullopt, 5, 6});
}

} // namespace Tests
} // namespace AES67
