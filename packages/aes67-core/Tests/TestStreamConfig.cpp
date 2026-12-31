//
// TestStreamConfig.cpp
// AES67 macOS Driver - Build #1
// Unit tests for StreamConfig: persistence, JSON serialization, path management
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamConfig.h"
#include "Driver/SDPParser.h"
#include "Profiles/ConfigPaths.h"
#include "support/OwnHome.h"
#include "support/SdpFixture.h"
#include "support/TempFolder.h"
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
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

TEST_CASE("A bracket after a stray quote, or between two, does not end the list") {
    auto config = StreamConfigManager::createConfig(
        createTestSDP("Stream 1", 5004, 2, 48000), createTestMapping(2, 0), "PLACE");
    const std::string plain = StreamConfigManager::toJSON({config, config});
    for (const char* edited : {"5\" Mix 1]", "5\" Mix 1] 7\" reel", "5\" Mix {1"}) {
        CAPTURE(edited);
        std::string json = plain;
        json.replace(json.find("PLACE"), 5, edited);
        const auto read = StreamConfigManager::fromJSON(json);
        REQUIRE(read.has_value());
        REQUIRE(read->size() == 2);
        CHECK(read->front().description == "5");
        CHECK(read->back().description == "PLACE");
    }
}

TEST_CASE("A source filter that cannot be read does not leave a chosen source standing") {
    auto config = StreamConfigManager::createConfig(
        createTestSDP("Stream 1", 5004, 2, 48000), createTestMapping(2, 0), "filtered");
    const auto filter = SDPSourceFilter::parse("incl IN IP4 239.69.83.171 10.0.0.1");
    REQUIRE(filter.has_value());
    config.sdp.sourceFilters.push_back(*filter);
    config.sdp.sourceChosen = true;
    const std::string plain = StreamConfigManager::toJSON({config});

    const auto intact = StreamConfigManager::fromJSON(plain);
    REQUIRE(intact.has_value());
    CHECK(intact->front().sdp.sourceChosen);

    // A stray quote inside the entry, and one before it.
    for (const char* at : {"10.0.0.1\"]", "incl IN"}) {
        CAPTURE(at);
        std::string json = plain;
        json.insert(json.find(at), "\"");
        const auto read = StreamConfigManager::fromJSON(json);
        REQUIRE(read.has_value());
        REQUIRE(read->size() == 1);
        CHECK_FALSE(read->front().sdp.sourceChosen);
    }
}

TEST_CASE("AES67_CONFIG_PATH settles which file, though it is still to be made") {
    const char* const before = std::getenv("AES67_CONFIG_PATH");
    const std::string kept = before != nullptr ? before : "";
    const AES67::TestSupport::OwnHome ownHome("config-override");
    const auto home = configSearchPaths(nullptr, "streams.json").front();
    std::filesystem::create_directories(std::filesystem::path(home).parent_path());
    std::ofstream(home) << "{}";

    const std::string wanted = home + ".not-made-yet";
    setenv("AES67_CONFIG_PATH", wanted.c_str(), 1);
    CHECK(StreamConfigManager().getConfigPath() == wanted);
    unsetenv("AES67_CONFIG_PATH");
    CHECK(StreamConfigManager().getConfigPath() == home);

    std::filesystem::remove(home);
    if (before != nullptr) setenv("AES67_CONFIG_PATH", kept.c_str(), 1);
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
// The file and what is lost of it
//

namespace {

using AES67::TestSupport::OwnHome;
using AES67::TestSupport::TempFolder;

/// A manager on a file of its own, in a folder that goes with it.
struct OwnFile {
    TempFolder folder;
    std::filesystem::path path{folder.path() / "streams.json"};
    std::filesystem::path backup{folder.path() / "streams.json.bak"};
    StreamConfigManager manager;

    explicit OwnFile(const std::string& name) : folder("streamconfig-" + name) {
        manager.setConfigPath(path.string());
    }
    void write(const std::string& text) const { std::ofstream(path) << text; }
    static std::string read(const std::filesystem::path& from) {
        std::ifstream file(from);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }
};

std::string twoStreams() {
    return StreamConfigManager::toJSON(
        {StreamConfigManager::createConfig(createTestSDP("One"), createTestMapping(2, 0)),
         StreamConfigManager::createConfig(createTestSDP("Two"), createTestMapping(2, 2))});
}

} // namespace

TEST_CASE("Entries are written back as they are, after the streams") {
    const auto list = StreamConfigManager::entriesFromJSON(twoStreams());
    REQUIRE(list.has_value());
    CHECK(list->whole);
    REQUIRE(list->streams.size() == 2);
    const std::vector<std::string> kept{list->streams[1].text, "{\n      \"unknown\": 1\n    }"};

    const auto again = StreamConfigManager::entriesFromJSON(
        StreamConfigManager::toJSON({*list->streams[0].config}, kept));
    REQUIRE(again.has_value());
    CHECK(again->whole);
    REQUIRE(again->streams.size() == 3);
    CHECK(again->streams[0].config->sdp.sessionName == "One");
    CHECK(again->streams[1].text == kept[0]);
    CHECK(again->streams[1].config->sdp.sessionName == "Two");
    CHECK(again->streams[2].text == kept[1]);
    CHECK_FALSE(again->streams[2].config.has_value());

    // With no stream before them, and with nothing at all.
    CHECK(StreamConfigManager::entriesFromJSON(StreamConfigManager::toJSON({}, kept))
              ->streams.size() == 2);
    const auto none = StreamConfigManager::entriesFromJSON(StreamConfigManager::toJSON({}));
    REQUIRE(none.has_value());
    CHECK(none->whole);
    CHECK(none->streams.empty());
}

TEST_CASE("A number out of range costs its entry and not the program") {
    std::string text = twoStreams();
    text.replace(text.find("\"routes\": []"), 12, "\"routes\": [99999999999, 1]");
    const auto list = StreamConfigManager::entriesFromJSON(text);
    REQUIRE(list.has_value());
    REQUIRE(list->streams.size() == 2);
    CHECK_FALSE(list->streams[0].config.has_value());
    CHECK(list->streams[1].config.has_value());
}

TEST_CASE("A file that is no list of streams stays, with a copy, until a save") {
    OwnFile file("corrupt");
    CHECK(file.manager.load().status == SavedStatus::NothingSaved);
    CHECK_FALSE(std::filesystem::exists(file.backup));

    // At two starts in a row: the first may not leave the second without one.
    file.write("{ \"streams\": [ half");
    for (int start = 0; start < 2; ++start) {
        CHECK(file.manager.load().status == SavedStatus::Unreadable);
        CHECK(OwnFile::read(file.path) == "{ \"streams\": [ half");
        CHECK(OwnFile::read(file.backup) == "{ \"streams\": [ half");
    }

    REQUIRE(file.manager.saveConfig({}));
    const SavedStreams none = file.manager.load();
    CHECK(none.status == SavedStatus::Read);
    CHECK(none.entries.empty());
    CHECK(OwnFile::read(file.backup) == "{ \"streams\": [ half");

    // An empty file is not one that was never written, and has nothing worth
    // the place of that copy.
    file.write("");
    CHECK(file.manager.load().status == SavedStatus::Unreadable);
    CHECK(OwnFile::read(file.backup) == "{ \"streams\": [ half");
    CHECK(file.manager.saveConfig({}));
}

TEST_CASE("Nothing is saved over a file that nobody has read") {
    OwnFile file("unread");
    const std::string text = twoStreams();
    file.write(text);
    CHECK_FALSE(file.manager.saveConfig({}));
    CHECK(OwnFile::read(file.path) == text);
    CHECK(file.manager.load().entries.size() == 2);
    CHECK(file.manager.saveConfig({}));

    // Another file is another one to read.
    file.write(text);
    file.manager.setConfigPath(file.path.string());
    CHECK_FALSE(file.manager.saveConfig({}));
    CHECK(OwnFile::read(file.path) == text);
}

TEST_CASE("A damaged file is not put over the copy of a good one") {
    OwnFile file("two-copies");
    const std::string good = twoStreams();
    std::ofstream(file.backup) << good;
    file.write("{ \"streams\": [ half");
    CHECK(file.manager.load().status == SavedStatus::Unreadable);
    CHECK(OwnFile::read(file.backup) == good);
    CHECK(OwnFile::read(file.path.string() + ".damaged") == "{ \"streams\": [ half");

    // Nor over one that cannot be read, which may be good.
    std::filesystem::permissions(file.backup, std::filesystem::perms::owner_write);
    if (std::ifstream(file.backup).is_open()) {
        MESSAGE("SKIP: this user reads everything");
        return;
    }
    file.write("{ \"streams\": [ other half");
    CHECK(file.manager.load().status == SavedStatus::Unreadable);
    std::filesystem::permissions(file.backup, std::filesystem::perms::owner_all);
    CHECK(OwnFile::read(file.backup) == good);
    CHECK(OwnFile::read(file.path.string() + ".damaged") == "{ \"streams\": [ other half");
}

TEST_CASE("A list that ends inside an entry leaves a copy of all of it") {
    // A closing quote lost and a bracket on that line: where the string ends is
    // not known, and the bracket ends the list.
    std::string text = twoStreams();
    text.replace(text.rfind("\"description\": \"\""), 17, "\"description\": \"Mix 1]");
    OwnFile file("half");
    file.write(text);
    const SavedStreams saved = file.manager.load();
    CHECK(saved.status == SavedStatus::Read);
    CHECK(saved.entries.size() == 1);
    CHECK(OwnFile::read(file.backup) == text);
}

TEST_CASE("Nothing is written over what could be neither read nor copied") {
    OwnFile file("unreadable");
    file.write(twoStreams());
    std::filesystem::permissions(file.path, std::filesystem::perms::owner_write);
    if (std::ifstream(file.path).is_open()) {
        MESSAGE("SKIP: this user reads everything");
        return;
    }
    CHECK(file.manager.load().status == SavedStatus::Unreadable);
    CHECK_FALSE(file.manager.saveConfig({}));

    std::filesystem::permissions(file.path, std::filesystem::perms::owner_all);
    CHECK(StreamConfigManager::fromJSON(OwnFile::read(file.path))->size() == 2);

    // Now that it can be copied, it is, and then the save goes ahead.
    CHECK(file.manager.saveConfig({}));
    CHECK(StreamConfigManager::fromJSON(OwnFile::read(file.backup))->size() == 2);
    CHECK(StreamConfigManager::fromJSON(OwnFile::read(file.path))->empty());
}

namespace {

/// Closes the folder of a file, or opens it again. False for who writes
/// everywhere.
bool takesNoNewFile(const OwnFile& file, bool closed = true) {
    using std::filesystem::perms;
    std::filesystem::permissions(file.folder.path(), closed ? perms::owner_read | perms::owner_exec
                                                            : perms::owner_all);
    return !std::ofstream(file.folder.path() / "new").is_open();
}

/// The one file of `folder` whose name ends like that, or nothing.
std::filesystem::path endingIn(const std::filesystem::path& folder, const std::string& end) {
    std::filesystem::path found;
    for (const auto& entry : std::filesystem::directory_iterator(folder)) {
        const std::string name = entry.path().filename().string();
        if (name.size() < end.size() || name.substr(name.size() - end.size()) != end) continue;
        CHECK(found.empty());
        found = entry.path();
    }
    return found;
}

} // namespace

TEST_CASE("In a folder that takes no new file the copies are in the home directory") {
    const OwnHome home("streamconfig");
    OwnFile file("closed");
    const std::string good = twoStreams();
    const std::string cut = good.substr(0, good.size() / 2);
    file.manager.setConfigPath(file.path.string());
    file.write(cut);
    if (!takesNoNewFile(file)) {
        MESSAGE("SKIP: this user writes everywhere");
        return;
    }
    CHECK(file.manager.load().status == SavedStatus::Unreadable);
    const std::filesystem::path copy = endingIn(home.settings(), "%2Fstreams.json.bak");
    REQUIRE_FALSE(copy.empty());
    CHECK(OwnFile::read(copy) == cut);
    CHECK(file.manager.saveConfig({}));
    CHECK(StreamConfigManager::fromJSON(OwnFile::read(file.path))->empty());

    // Another file of that name has its own, and neither is put over the other.
    OwnFile other("closed-too");
    other.manager.setConfigPath(other.path.string());
    other.write("{ \"streams\": [ other");
    REQUIRE(takesNoNewFile(other));
    CHECK(other.manager.load().status == SavedStatus::Unreadable);
    CHECK(OwnFile::read(copy) == cut);
    CHECK(std::distance(std::filesystem::directory_iterator(home.settings()), {}) == 2);

    // What a crash cut short is whole there, also for a start that finds the
    // folder open again.
    std::filesystem::path whole = copy;
    whole.replace_extension(".whole");
    std::ofstream(whole) << good;
    file.write(cut);
    CHECK(file.manager.load().entries.size() == 2);
    takesNoNewFile(file, false);
    file.manager.setConfigPath(file.path.string());
    CHECK(file.manager.load().entries.size() == 2);
    CHECK(file.manager.saveConfig({}));
    CHECK(StreamConfigManager::fromJSON(OwnFile::read(file.path))->empty());
    CHECK_FALSE(std::filesystem::exists(whole));
}

TEST_CASE("A copy that is next to the file already is the one that is used") {
    const OwnHome home("streamconfig");
    OwnFile file("copy-there");
    file.write("{ \"streams\": [ half");
    std::ofstream(file.backup) << "older";
    if (!takesNoNewFile(file)) {
        MESSAGE("SKIP: this user writes everywhere");
        return;
    }
    CHECK(file.manager.load().status == SavedStatus::Unreadable);
    CHECK(OwnFile::read(file.backup) == "{ \"streams\": [ half");

    // With a good list, or what may be one, it is left alone.
    const std::string good = twoStreams();
    for (const bool readable : {true, false}) {
        CAPTURE(readable);
        std::ofstream(file.backup) << good;
        if (!readable) std::filesystem::permissions(file.backup, std::filesystem::perms::owner_write);
        CHECK(file.manager.load().status == SavedStatus::Unreadable);
        std::filesystem::permissions(file.backup, std::filesystem::perms::owner_all);
        CHECK(OwnFile::read(file.backup) == good);
        const std::filesystem::path copy = endingIn(home.settings(), ".bak");
        REQUIRE_FALSE(copy.empty());
        CHECK(OwnFile::read(copy) == "{ \"streams\": [ half");
        std::filesystem::remove(copy);
    }
}

TEST_CASE("A link to a file that is not there is something that is there") {
    OwnFile file("link");
    std::filesystem::create_symlink(file.folder.path() / "gone.json", file.path);
    CHECK(file.manager.load().status == SavedStatus::Unreadable);
}

namespace {

/// A place that is no file, and that can be full.
struct Shelf : TextStore {
    struct Contents {
        StoredText held;
        bool full{false};
    };
    explicit Shelf(Contents& contents) : contents(contents) {}
    StoredText read() const override { return contents.held; }
    bool write(const std::string& text) override {
        if (contents.full) return false;
        contents.held = {StoredText::Status::Read, text};
        return true;
    }
    Contents& contents;
};

} // namespace

TEST_CASE("The streams are kept wherever the stores keep them") {
    Shelf::Contents store;
    Shelf::Contents backup;
    Shelf::Contents damaged;
    StreamConfigManager manager(std::make_unique<Shelf>(store), std::make_unique<Shelf>(backup),
                                std::make_unique<Shelf>(damaged));
    CHECK(manager.load().status == SavedStatus::NothingSaved);
    REQUIRE(manager.saveConfig(
        {StreamConfigManager::createConfig(createTestSDP("One"), createTestMapping(2, 0))}));
    CHECK(manager.load().entries.size() == 1);

    // Full: it says so, and what was there still is.
    const std::string before = store.held.text;
    store.full = true;
    CHECK_FALSE(manager.saveConfig({}));
    CHECK(store.held.text == before);
    store.full = false;

    // No room for the copy of what is not understood: nothing goes over it.
    store.held.text = "half";
    backup.full = true;
    CHECK(manager.load().status == SavedStatus::Unreadable);
    CHECK_FALSE(manager.saveConfig({}));
    CHECK(store.held.text == "half");
    backup.full = false;
    CHECK(manager.saveConfig({}));
    CHECK(backup.held.text == "half");
    CHECK(damaged.held.text.empty());
}

//
// Main Test Runner
//

