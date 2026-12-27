//
// TestStreamConfig.cpp
// AES67 macOS Driver - Build #1
// Unit tests for StreamConfig: persistence, JSON serialization, path management
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamConfig.h"
#include "Driver/SDPParser.h"
#include "support/SdpFixture.h"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <cassert>
#include <cstring>

using namespace AES67;



//
// Helper Functions
//

// The session and the mapping both suites start from are one fixture in the
// core's test support: two copies of it drift, and when they do the suites
// stop testing the same stream while still looking as though they do.
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;

//
// PersistedStreamConfig Tests
//

TEST_CASE("Persisted Stream Config Creation") {
    std::cout << "Test: PersistedStreamConfig creation... ";

    PersistedStreamConfig config;
    config.sdp = createTestSDP();
    config.mapping = createTestMapping();

    CHECK(!config.sdp.sessionName.empty());
    CHECK(config.mapping.streamChannelCount == 2);
    CHECK(config.enabled == true);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Persisted Stream Config Validation") {
    std::cout << "Test: PersistedStreamConfig validation... ";

    // Valid config
    PersistedStreamConfig validConfig;
    validConfig.sdp = createTestSDP();
    validConfig.mapping = createTestMapping();
    CHECK(validConfig.isValid());

    // Invalid: missing SDP
    PersistedStreamConfig invalidSDP;
    invalidSDP.mapping = createTestMapping();
    CHECK(!invalidSDP.isValid());

    // Invalid: out-of-range mapping
    PersistedStreamConfig invalidMapping;
    invalidMapping.sdp = createTestSDP();
    invalidMapping.mapping = createTestMapping(128, 1);  // Would exceed 128
    CHECK(!invalidMapping.isValid());

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Persisted Stream Config Metadata") {
    std::cout << "Test: PersistedStreamConfig metadata... ";

    // The stream and its mapping are what the metadata below hangs off; this
    // case is about the metadata, and the Creation case above is where the
    // two of them are checked.
    PersistedStreamConfig config;
    config.description = "Test configuration";
    config.createdTimestamp = 1234567890;
    config.modifiedTimestamp = 1234567900;
    config.jitterBufferDepth = 512;
    config.networkInterface = "en0";

    CHECK(config.description == "Test configuration");
    CHECK(config.createdTimestamp == 1234567890);
    CHECK(config.modifiedTimestamp == 1234567900);
    CHECK(config.jitterBufferDepth == 512);
    CHECK(config.networkInterface == "en0");

    std::cout << "PASS" << std::endl;
}

//
// JSON Serialization Tests
//

TEST_CASE("Config To JSON") {
    std::cout << "Test: PersistedStreamConfig to JSON serialization... ";

    PersistedStreamConfig config = StreamConfigManager::createConfig(
        createTestSDP("MyStream", 5004, 4, 48000),
        createTestMapping(4, 0),
        "Test Description"
    );

    std::string json = StreamConfigManager::configToJSON(config);

    CHECK(!json.empty());
    CHECK(json.find("\"sessionName\"") != std::string::npos);
    CHECK(json.find("MyStream") != std::string::npos);
    CHECK(json.find("Test Description") != std::string::npos);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Config From JSON") {
    std::cout << "Test: PersistedStreamConfig from JSON deserialization... ";

    // Create original config
    PersistedStreamConfig original = StreamConfigManager::createConfig(
        createTestSDP("RoundTrip", 5004, 2, 48000),
        createTestMapping(2, 0),
        "Round trip test"
    );

    // Serialize to JSON
    std::string json = StreamConfigManager::configToJSON(original);

    // Deserialize
    auto parsed = StreamConfigManager::configFromJSON(json);

    CHECK(parsed.has_value());
    CHECK(parsed->sdp.sessionName == original.sdp.sessionName);
    CHECK(parsed->mapping.streamID == original.mapping.streamID);
    CHECK(parsed->description == original.description);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("A stream with no meaningful name keeps it through the settings file") {
    // "s= ", RFC 4566 sec 5.3: one space is a value, and a reader that trimmed
    // it would hand back a stream that no longer validates.
    const auto original = StreamConfigManager::createConfig(
        createTestSDP(" ", 5004, 2, 48000), createTestMapping(2, 0), "");
    const auto parsed =
        StreamConfigManager::configFromJSON(StreamConfigManager::configToJSON(original));
    REQUIRE(parsed.has_value());
    CHECK(parsed->sdp.sessionName == " ");
}

TEST_CASE("Whose stream a sink takes, and from which source, survive the settings file") {
    auto config = StreamConfigManager::createConfig(
        createTestSDP("Stream 1", 5004, 2, 48000), createTestMapping(2, 0), "");
    const std::string plain = StreamConfigManager::configToJSON(config);
    CHECK(plain.find("senderName") == std::string::npos);
    const auto without = StreamConfigManager::configFromJSON(plain);
    REQUIRE(without.has_value());
    CHECK_FALSE(without->sdp.senderName.has_value());
    CHECK_FALSE(without->sdp.sourceChosen);

    config.sdp.senderName = "Stream \"2\"";
    config.sdp.sourceChosen = true;
    const auto with = StreamConfigManager::configFromJSON(StreamConfigManager::configToJSON(config));
    REQUIRE(with.has_value());
    CHECK(with->sdp.sessionName == "Stream 1");
    CHECK(with->sdp.senderName == config.sdp.senderName);
    CHECK(with->sdp.sourceChosen);
}

TEST_CASE("A name with brackets in it is a name, and not structure") {
    for (const char* name : {"Mix [1", "Mix 1]", "Mix {St}", "Mix {St", "Mix St}", "\\\"[{ \\"}) {
        CAPTURE(name);
        auto config = StreamConfigManager::createConfig(
            createTestSDP("Stream 1", 5004, 2, 48000), createTestMapping(2, 0), name);
        config.sdp.sessionInfo = name;
        config.sdp.senderName = name;
        config.sdp.sourceChosen = true;
        config.mapping.streamName = name;
        const std::string written = StreamConfigManager::toJSON({config, config});

        // And as versions before the brackets were escaped wrote it.
        std::string older = written;
        const std::pair<std::string, std::string> escapes[] = {
            {"\\u005b", "["}, {"\\u005d", "]"}, {"\\u007b", "{"}, {"\\u007d", "}"}};
        for (const auto& [escape, bracket] : escapes) {
            for (size_t at; (at = older.find(escape)) != std::string::npos;) {
                older.replace(at, escape.size(), bracket);
            }
        }

        for (const std::string& json : {written, older}) {
            CAPTURE(json);
            const auto read = StreamConfigManager::fromJSON(json);
            REQUIRE(read.has_value());
            REQUIRE(read->size() == 2);
            CHECK(read->back().description == name);
            CHECK(read->back().sdp.senderName == config.sdp.senderName);
            CHECK(read->back().sdp.sourceChosen);
            CHECK(read->back().mapping.streamName == name);
            CHECK(read->back().mapping.routes == config.mapping.routes);
        }
    }
}

TEST_CASE("A quote too many in an edited file costs a name and not the streams") {
    const auto config = StreamConfigManager::createConfig(
        createTestSDP("Stream 1", 5004, 2, 48000), createTestMapping(2, 0), "5 inch");
    std::string json = StreamConfigManager::toJSON({config, config});
    json.insert(json.find("5 inch") + 1, "\"");
    const auto read = StreamConfigManager::fromJSON(json);
    REQUIRE(read.has_value());
    REQUIRE(read->size() == 2);
    CHECK(read->front().description == "5");
    CHECK(read->back().description == "5 inch");
}

TEST_CASE("Two quotes too many do not hide what stands between them") {
    auto config = StreamConfigManager::createConfig(
        createTestSDP("5 inch A", 5004, 2, 48000), createTestMapping(2, 0), "5 inch B");
    config.mapping.streamName = "5 inch C";
    auto bracketed = config;
    bracketed.description = "PLACE";
    const std::string plain = StreamConfigManager::toJSON({config, bracketed, config});
    const auto quoteIn = [](std::string& json, size_t at) { json.insert(at + 1, "\""); };

    // In both names of one stream, and in the descriptions of two.
    std::string names = plain;
    quoteIn(names, names.find("5 inch C"));
    quoteIn(names, names.find("5 inch A"));
    std::string descriptions = plain;
    quoteIn(descriptions, descriptions.rfind("5 inch B"));
    quoteIn(descriptions, descriptions.find("5 inch B"));
    for (std::string json : {names, descriptions}) {
        // And a name as earlier versions wrote it is still only a name.
        json.replace(json.find("PLACE"), 5, "Mix [1}");
        CAPTURE(json);
        const auto read = StreamConfigManager::fromJSON(json);
        REQUIRE(read.has_value());
        REQUIRE(read->size() == 3);
        CHECK((*read)[1].description == "Mix [1}");
        for (const auto& stream : *read) CHECK(stream.mapping.routes == config.mapping.routes);
    }
}

TEST_CASE("What the interface was set to is written, not the address found for it") {
    // "auto" is another address on another network; the one found for it today
    // is for this run only.
    PersistedStreamConfig config = StreamConfigManager::createConfig(
        createTestSDP("Auto", 5004, 2, 48000), createTestMapping(2, 0), "");
    config.networkInterface = "192.168.1.20";
    CHECK(StreamConfigManager::configToJSON(config).find("192.168.1.20") != std::string::npos);

    config.networkInterfaceSetting = "auto";
    const std::string json = StreamConfigManager::configToJSON(config);
    CHECK(json.find("\"networkInterface\": \"auto\"") != std::string::npos);
    CHECK(json.find("192.168.1.20") == std::string::npos);
}

TEST_CASE("Multiple Configs JSON") {
    std::cout << "Test: Multiple configs JSON serialization... ";

    std::vector<PersistedStreamConfig> configs;

    for (int i = 0; i < 3; ++i) {
        auto config = StreamConfigManager::createConfig(
            createTestSDP("Stream" + std::to_string(i), 5004 + i * 2, 2, 48000),
            createTestMapping(2, i * 2),
            "Config " + std::to_string(i)
        );
        configs.push_back(config);
    }

    std::string json = StreamConfigManager::toJSON(configs);

    CHECK(!json.empty());
    CHECK(json.find("Stream0") != std::string::npos);
    CHECK(json.find("Stream1") != std::string::npos);
    CHECK(json.find("Stream2") != std::string::npos);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Multiple Configs Round Trip") {
    std::cout << "Test: Multiple configs round-trip (serialize/deserialize)... ";

    // Create multiple configs
    std::vector<PersistedStreamConfig> original;
    for (int i = 0; i < 3; ++i) {
        auto config = StreamConfigManager::createConfig(
            createTestSDP("Test" + std::to_string(i), 5004 + i * 2, i + 2, 48000),
            createTestMapping(i + 2, i * 2)
        );
        original.push_back(config);
    }

    // Serialize
    std::string json = StreamConfigManager::toJSON(original);

    // Deserialize
    auto parsed = StreamConfigManager::fromJSON(json);

    CHECK(parsed.has_value());
    CHECK(parsed->size() == 3);

    for (size_t i = 0; i < original.size(); ++i) {
        CHECK((*parsed)[i].sdp.sessionName == original[i].sdp.sessionName);
    }

    std::cout << "PASS" << std::endl;
}

//
// Path Management Tests
//

TEST_CASE("Config Search Paths") {
    std::cout << "Test: Config search paths are valid... ";

    auto paths = StreamConfigManager::getConfigSearchPaths();

    CHECK(!paths.empty());
    CHECK(paths.size() >= 2);

    // Both paths end in the same tail, so a search for
    // "Library/Application Support" matches either one and tells them apart
    // from nothing. The system copy is that absolute path; the user's is the
    // same tail under $HOME.
    const std::string systemPath = "/Library/Application Support/AES67Driver/streams.json";
    const char* home = std::getenv("HOME");
    REQUIRE(home != nullptr);
    const std::string userPath = std::string(home) + systemPath;

    const auto userAt = std::find(paths.begin(), paths.end(), userPath);
    const auto systemAt = std::find(paths.begin(), paths.end(), systemPath);

    REQUIRE(userAt != paths.end());
    REQUIRE(systemAt != paths.end());

    // The user's own file is read before the system-wide one.
    CHECK(userAt < systemAt);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Config Path Priority") {
    std::cout << "Test: Config path priority order... ";

    auto paths = StreamConfigManager::getConfigSearchPaths();

    // First path should be from AES67_CONFIG_PATH if set, or empty initially
    // For test, just verify the structure is reasonable
    CHECK(!paths.empty());

    // Verify no duplicate paths
    for (size_t i = 0; i < paths.size(); ++i) {
        for (size_t j = i + 1; j < paths.size(); ++j) {
            CHECK(paths[i] != paths[j]);
        }
    }

    std::cout << "PASS" << std::endl;
}

//
// StreamConfigManager Tests
//

TEST_CASE("Stream Config Manager Creation") {
    std::cout << "Test: StreamConfigManager creation... ";

    StreamConfigManager manager;

    std::string configPath = manager.getConfigPath();
    CHECK(!configPath.empty());

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Stream Config Manager Set Path") {
    std::cout << "Test: StreamConfigManager custom path... ";

    StreamConfigManager manager;

    manager.setConfigPath("/tmp/test_aes67_config.json");

    std::string path = manager.getConfigPath();
    CHECK(path == "/tmp/test_aes67_config.json");

    std::cout << "PASS" << std::endl;
}

//
// Helper Function Tests
//

TEST_CASE("Create Config") {
    std::cout << "Test: StreamConfigManager::createConfig helper... ";

    auto config = StreamConfigManager::createConfig(
        createTestSDP("HelperTest", 5004, 4, 48000),
        createTestMapping(4, 0),
        "Helper test description"
    );

    CHECK(!config.sdp.sessionName.empty());
    CHECK(!config.mapping.streamID.isNull());
    CHECK(config.description == "Helper test description");
    CHECK(config.createdTimestamp > 0);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Get Current Timestamp") {
    std::cout << "Test: StreamConfigManager::getCurrentTimestamp... ";

    uint64_t ts1 = StreamConfigManager::getCurrentTimestamp();
    uint64_t ts2 = StreamConfigManager::getCurrentTimestamp();

    CHECK(ts1 > 0);
    CHECK(ts2 >= ts1);

    std::cout << "PASS" << std::endl;
}


TEST_CASE("Routes Survive A Round Trip, And The Older Shape Is Still Read") {
    std::cout << "Test: routes through JSON, and the shape written before them... ";

    PersistedStreamConfig config = StreamConfigManager::createConfig(
        createTestSDP("Routed", 5004, 3, 48000), createTestMapping(3, 0), "Routed");
    // One input channel onto two of the device's, which is what an array
    // indexed by input channel could never say.
    config.mapping.routes = {{0, 40}, {0, 41}, {1, 90}};

    const std::string json = StreamConfigManager::configToJSON(config);
    const auto read = StreamConfigManager::configFromJSON(json);
    REQUIRE(read.has_value());
    CHECK(read->mapping.routes == config.mapping.routes);

    // The same file as one written before routes existed: one device channel
    // per input channel, in order, with -1 for a channel that went nowhere.
    std::string older = json;
    const size_t at = older.find("\"routes\": [");
    REQUIRE(at != std::string::npos);
    older.replace(at, older.find(']', at) + 1 - at, "\"channelMap\": [7, -1, 9]");

    const auto upgraded = StreamConfigManager::configFromJSON(older);
    REQUIRE(upgraded.has_value());
    const std::vector<ChannelRoute> expected{{0, 7}, {2, 9}};
    CHECK(upgraded->mapping.routes == expected);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("The Role Is Written Down, And An Older File Falls Back To The Direction") {
    std::cout << "Test: isTransmit through JSON, and the file written before it... ";

    PersistedStreamConfig config = StreamConfigManager::createConfig(
        createTestSDP("Sender", 5004, 2, 48000), createTestMapping(2, 0), "Sender");
    config.isTransmit = true;

    const std::string json = StreamConfigManager::configToJSON(config);
    const auto read = StreamConfigManager::configFromJSON(json);
    REQUIRE(read.has_value());
    CHECK(read->isTransmit);
    // And the announcement still says what a reader of it can do, which is
    // receive: the role is not carried by that line any more.
    CHECK(read->sdp.direction == "recvonly");

    // A file written before the field existed. All such a file carries about
    // the role is the direction it was announced with, which is what used to
    // be read -- so that reading is what it falls back to, both ways round.
    std::string older = json;
    const size_t at = older.find("\"isTransmit\"");
    REQUIRE(at != std::string::npos);
    older.erase(at, older.find('\n', at) + 1 - at);

    const auto asReceiver = StreamConfigManager::configFromJSON(older);
    REQUIRE(asReceiver.has_value());
    CHECK_FALSE(asReceiver->isTransmit);

    std::string olderSendonly = older;
    const size_t direction = olderSendonly.find("\"direction\": \"recvonly\"");
    REQUIRE(direction != std::string::npos);
    olderSendonly.replace(direction, std::strlen("\"direction\": \"recvonly\""),
                          "\"direction\": \"sendonly\"");

    const auto asSender = StreamConfigManager::configFromJSON(olderSendonly);
    REQUIRE(asSender.has_value());
    CHECK(asSender->isTransmit);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Source Filters Survive A Round Trip, And An Older File Has None") {
    std::cout << "Test: source filters through JSON, and the file written before them... ";

    PersistedStreamConfig config = StreamConfigManager::createConfig(
        createTestSDP("Filtered", 5004, 2, 48000), createTestMapping(2, 0), "Filtered");
    config.sdp.sourceAddress = "10.0.0.1";
    for (const char* value : {"incl IN IP4 239.69.83.171 10.0.0.1 10.0.0.2",
                              "excl IN IP4 * 10.0.0.66"}) {
        const auto filter = SDPSourceFilter::parse(value);
        REQUIRE(filter.has_value());
        config.sdp.sourceFilters.push_back(*filter);
    }

    const std::string json = StreamConfigManager::configToJSON(config);
    CHECK(json.find("\"sourceFilters\": [\"incl IN IP4 239.69.83.171 10.0.0.1 10.0.0.2\", "
                    "\"excl IN IP4 * 10.0.0.66\"]") != std::string::npos);
    const auto read = StreamConfigManager::configFromJSON(json);
    REQUIRE(read.has_value());
    REQUIRE(read->sdp.sourceFilters.size() == 2);
    CHECK(read->sdp.sourceFilters[0].toString() == "incl IN IP4 239.69.83.171 10.0.0.1 10.0.0.2");
    CHECK(read->sdp.sourceFilters[1].toString() == "excl IN IP4 * 10.0.0.66");

    // A file from before they were kept says where the stream came from and
    // not that nobody else may send it, so it filters nothing.
    std::string older = json;
    const size_t at = older.find("\"sourceFilters\"");
    REQUIRE(at != std::string::npos);
    older.erase(at, older.find('\n', at) + 1 - at);

    const auto unfiltered = StreamConfigManager::configFromJSON(older);
    REQUIRE(unfiltered.has_value());
    CHECK(unfiltered->sdp.sourceAddress == "10.0.0.1");
    CHECK(unfiltered->sdp.sourceFilters.empty());

    std::cout << "PASS" << std::endl;
}

//
// Main Test Runner
//

