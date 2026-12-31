//
// TestSavedStreams.cpp
// AES67 macOS Driver
//
// What the settings file still has after a start that could not use all of it.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/StreamManager.h"
#include "support/ConfigFile.h"
#include "support/ManagerFixture.h"
#include "support/SdpFixture.h"
#include "support/StillClocks.h"

#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace AES67;
using AES67::TestSupport::ConfigFile;
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;
using AES67::TestSupport::ManagerFixture;

namespace {

PersistedStreamConfig saved(const std::string& name, uint16_t firstChannel, uint32_t rate = 48000) {
    PersistedStreamConfig config = StreamConfigManager::createConfig(
        createTestSDP(name, 5004, 2, rate), createTestMapping(2, firstChannel), "About " + name);
    config.createdTimestamp = 1000;
    config.modifiedTimestamp = 2000;
    return config;
}

/// The entries of the file by their text.
std::multiset<std::string> entriesOf(const ConfigFile& file) {
    std::multiset<std::string> texts;
    const auto list = StreamConfigManager::entriesFromJSON(file.text());
    REQUIRE(list.has_value());
    CHECK(list->whole);
    for (const SavedStream& stream : list->streams) texts.insert(stream.text);
    return texts;
}

} // namespace

TEST_CASE("What Was Not Loaded Is Still In The File, As It Was, After Every Save") {
    const ConfigFile file("kept");
    PersistedStreamConfig disabled = saved("Disabled [1]", 2);
    disabled.enabled = false;
    const PersistedStreamConfig refused = saved("Refused", 4, 96000);
    const PersistedStreamConfig overlapping = saved("Overlapping", 0);

    // One with what no version of this knows, and one that cannot be read.
    std::string text =
        StreamConfigManager::toJSON({saved("Good", 0), disabled, refused, overlapping});
    const std::string about = "\"description\": \"About Refused\",";
    REQUIRE(text.find(about) != std::string::npos);
    text.insert(text.find(about), "\"later\": {\"field\": 1},\n      ");
    text.insert(text.rfind("\n  ]"), ",\n    {\n      \"sdp\": \"no session\"\n    }");
    file.write(text);
    std::multiset<std::string> untouched = entriesOf(file);
    REQUIRE(untouched.size() == 5);

    ManagerFixture mac;
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    REQUIRE(mac.manager.getStreamCount() == 1);
    const std::vector<UnloadedStream> unloaded = mac.manager.getUnloadedStreams();
    REQUIRE(unloaded.size() == 4);
    CHECK(unloaded[0].name == "Disabled [1]");
    CHECK(unloaded[0].id == disabled.mapping.streamID);
    CHECK(unloaded[0].reason == "it is disabled");
    CHECK(unloaded[1].reason.rfind("Sample rate mismatch", 0) == 0);
    CHECK(unloaded[2].reason == "its device channels are taken or do not exist");
    CHECK(unloaded[3].reason == "it cannot be read");
    CHECK(unloaded[3].id.isNull());

    // A stream added and removed is two saves.
    const StreamID added = mac.manager.addStream(createTestSDP("Added", 5004, 2, 48000));
    REQUIRE_FALSE(added.isNull());
    CHECK(entriesOf(file).size() == 6);
    REQUIRE(mac.manager.removeStream(added));
    const std::multiset<std::string> after = entriesOf(file);
    CHECK(after.size() == 5);
    for (const UnloadedStream& stream : unloaded) {
        CAPTURE(stream.name);
        CHECK(untouched.count(stream.text) == 1);
        CHECK(after.count(stream.text) == 1);
    }

    // Until the user removes it.
    CHECK(mac.manager.removeStream(refused.mapping.streamID));
    CHECK_FALSE(mac.manager.removeStream(refused.mapping.streamID));
    CHECK(mac.manager.getUnloadedStreams().size() == 3);
    CHECK(entriesOf(file).size() == 4);
    CHECK(file.text().find("Refused") == std::string::npos);
}

TEST_CASE("One Refused At A Start And Taken At The Next Is There Once") {
    const ConfigFile file("later");
    const PersistedStreamConfig fast = saved("Fast", 0, 96000);
    file.write(StreamConfigManager::toJSON({fast}));
    {
        ManagerFixture mac;
        CHECK(mac.manager.loadSavedStreams() == SavedStatus::Read);
        CHECK(mac.manager.getStreamCount() == 0);
        REQUIRE(mac.manager.saveAllStreams());
    }
    {
        ManagerFixture mac;
        REQUIRE(mac.manager.setDeviceSampleRate(96000));
        REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
        CHECK(mac.manager.hasStream(fast.mapping.streamID));
        CHECK(mac.manager.getUnloadedStreams().empty());
        REQUIRE(mac.manager.saveAllStreams());
    }
    CHECK(entriesOf(file).size() == 1);
}

TEST_CASE("One Not Loaded Is Tried Again When What Was In Its Way Changes") {
    const ConfigFile file("retried");
    const PersistedStreamConfig first = saved("First", 0);
    const PersistedStreamConfig overlapping = saved("Overlapping", 0);
    const PersistedStreamConfig fast = saved("Fast", 4, 96000);
    PersistedStreamConfig disabled = saved("Disabled", 6);
    disabled.enabled = false;
    file.write(StreamConfigManager::toJSON({first, overlapping, fast, disabled}));

    ManagerFixture mac;
    std::vector<std::string> added;
    mac.manager.setStreamAddedCallback(
        [&added](const StreamInfo& info) { added.push_back(info.name); });
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    REQUIRE(mac.manager.getStreamCount() == 1);
    REQUIRE(mac.manager.getUnloadedStreams().size() == 3);

    // Its channels are free.
    REQUIRE(mac.manager.removeStream(first.mapping.streamID));
    CHECK(mac.manager.hasStream(overlapping.mapping.streamID));
    CHECK(added == std::vector<std::string>{"First", "Overlapping"});
    CHECK(mac.manager.getUnloadedStreams().size() == 2);

    // A rate that is refused changes nothing; the one it was saved at does.
    CHECK_FALSE(mac.manager.setDeviceSampleRate(96000));
    CHECK_FALSE(mac.manager.hasStream(fast.mapping.streamID));
    REQUIRE(mac.manager.removeStream(overlapping.mapping.streamID));
    REQUIRE(mac.manager.setDeviceSampleRate(96000));
    CHECK(mac.manager.hasStream(fast.mapping.streamID));

    // A disabled one stays where it is.
    const std::vector<UnloadedStream> left = mac.manager.getUnloadedStreams();
    REQUIRE(left.size() == 1);
    CHECK(left.front().name == "Disabled");
    CHECK(left.front().reason == "it is disabled");
    CHECK(entriesOf(file).size() == 2);
}

TEST_CASE("One Not Loaded Is Tried Again When A Mapping Frees Its Channels") {
    const ConfigFile file("moved");
    const PersistedStreamConfig first = saved("First", 0);
    const PersistedStreamConfig overlapping = saved("Overlapping", 0);
    file.write(StreamConfigManager::toJSON({first, overlapping}));

    ManagerFixture mac;
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    REQUIRE(mac.manager.getStreamCount() == 1);

    // The same channels: nothing is free.
    REQUIRE(mac.manager.updateMapping(first.mapping.streamID, createTestMapping(2, 0)));
    CHECK_FALSE(mac.manager.hasStream(overlapping.mapping.streamID));

    REQUIRE(mac.manager.updateMapping(first.mapping.streamID, createTestMapping(2, 4)));
    CHECK(mac.manager.hasStream(overlapping.mapping.streamID));
    CHECK(mac.manager.getUnloadedStreams().empty());
    CHECK(entriesOf(file).size() == 2);
}

TEST_CASE("Starting And Stopping The Audio Says Which Streams Changed") {
    const ConfigFile file("states");
    file.write(StreamConfigManager::toJSON({}));
    ManagerFixture mac;
    const StreamID id = mac.manager.addStream(createTestSDP("Heard", 5004, 2, 48000));
    REQUIRE_FALSE(id.isNull());

    std::vector<StreamState> told;
    mac.manager.setStreamStatusCallback(
        [&told](const StreamInfo& info) { told.push_back(info.state); });

    mac.manager.setIOActive(true);
    REQUIRE(told.size() == 1);
    CHECK(told.back() == mac.manager.getStreamInfo(id)->state);
    CHECK(told.back() != StreamState::Idle);
    mac.manager.setIOActive(true);
    CHECK(told.size() == 1);
    mac.manager.setIOActive(false);
    CHECK(told.back() == StreamState::Idle);
}

TEST_CASE("A Channel That A Kept Stream Had Can Be Used, And It Goes On Being Kept") {
    const ConfigFile file("taken");
    const PersistedStreamConfig fast = saved("Fast", 0, 96000);
    file.write(StreamConfigManager::toJSON({fast}));
    {
        ManagerFixture mac;
        mac.manager.loadSavedStreams();
        REQUIRE_FALSE(mac.manager.addStream(createTestSDP("New", 5004, 2, 48000)).isNull());
    }
    // The one that runs is the first in the file, so it is the one that has
    // the channels at the next start too.
    ManagerFixture mac;
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    CHECK(mac.manager.getActiveStreams().front().name == "New");
    REQUIRE(mac.manager.getUnloadedStreams().size() == 1);
    CHECK(mac.manager.getUnloadedStreams().front().name == "Fast");
}

TEST_CASE("Two Entries With One Id Are Two, And Are Removed One By One") {
    const ConfigFile file("one-id");
    const PersistedStreamConfig first = saved("First", 0);
    PersistedStreamConfig second = saved("Second", 2);
    second.mapping.streamID = first.mapping.streamID;
    file.write(StreamConfigManager::toJSON({first, second}));

    ManagerFixture mac;
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    REQUIRE(mac.manager.getUnloadedStreams().size() == 1);
    CHECK(mac.manager.getUnloadedStreams().front().name == "Second");
    CHECK(mac.manager.getUnloadedStreams().front().reason == "another stream has its id");
    REQUIRE(mac.manager.saveAllStreams());
    CHECK(entriesOf(file).size() == 2);

    CHECK(mac.manager.removeStream(first.mapping.streamID));
    // The id is free, so the second is loaded now.
    REQUIRE(mac.manager.getStreamCount() == 1);
    CHECK(mac.manager.getActiveStreams().front().name == "Second");
    CHECK(entriesOf(file).size() == 1);
    CHECK(mac.manager.removeStream(first.mapping.streamID));
    CHECK(mac.manager.getStreamCount() == 0);
    CHECK(entriesOf(file).empty());
}

TEST_CASE("A Saved Sender Counts With The Senders") {
    const ConfigFile file("sender");
    PersistedStreamConfig sender = saved("Out", 2);
    sender.isTransmit = true;
    file.write(StreamConfigManager::toJSON({saved("In", 0), sender}));

    ManagerFixture mac;
    mac.manager.setUsableChannelCount(2);   // of the inputs, which "In" fills
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    CHECK(mac.manager.hasStream(sender.mapping.streamID));
    CHECK(mac.manager.getUnloadedStreams().empty());
}

TEST_CASE("One Refused At Every Start And Added By Hand Each Time Is In The File Once") {
    const ConfigFile file("again");
    // The second wants the channels of the first, at each start.
    const PersistedStreamConfig late = saved("Late", 0);
    PersistedStreamConfig sender = saved("Late", 0);
    sender.isTransmit = true;
    file.write(StreamConfigManager::toJSON({saved("First", 0), late, sender}));

    ManagerFixture mac;
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    REQUIRE(mac.manager.getUnloadedStreams().size() == 2);

    // Another stream in any one respect is not it.
    for (const int respect : {0, 1, 2, 3, 4}) {
        CAPTURE(respect);
        SDPSession other = late.sdp;
        if (respect == 0) other.sessionName = "Later";
        if (respect == 1) other.connectionAddress = "239.69.1.99";
        if (respect == 2) other.port = 5010;
        if (respect == 3) other.encoding = "L16";
        if (respect == 4) other.numChannels = 1;
        REQUIRE_FALSE(mac.manager.addStream(other).isNull());
        CHECK(mac.manager.getUnloadedStreams().size() == 2);
    }

    REQUIRE_FALSE(mac.manager.addStream(late.sdp).isNull());
    REQUIRE(mac.manager.getUnloadedStreams().size() == 1);
    CHECK(mac.manager.getUnloadedStreams().front().id == sender.mapping.streamID);
    CHECK(entriesOf(file).size() == 8);
}

TEST_CASE("The Streams Are Loaded From And Saved To The Store That Is Given") {
    struct Full : TextStore {
        StoredText read() const override { return {StoredText::Status::Read, "{\"streams\": []}"}; }
        bool write(const std::string&) override { return false; }
    };
    auto in = makeRings(64);
    auto out = makeRings(64);
    TestSupport::StillClocks clocks(true);
    StreamManager manager(in, out, clocks,
                          std::make_unique<StreamConfigManager>(
                              std::make_unique<Full>(), std::make_unique<Full>(),
                              std::make_unique<Full>()));
    CHECK(manager.loadSavedStreams() == SavedStatus::Read);
    CHECK_FALSE(manager.saveAllStreams());
}

TEST_CASE("An Entry Without An Id Is Kept, And No Call Without One Removes It") {
    const ConfigFile file("no-id");
    PersistedStreamConfig nameless = saved("Nameless", 0);
    nameless.mapping.streamID = StreamID::null();
    file.write(StreamConfigManager::toJSON({nameless}));

    ManagerFixture mac;
    CHECK(mac.manager.loadSavedStreams() == SavedStatus::Read);
    REQUIRE(mac.manager.getUnloadedStreams().size() == 1);
    CHECK_FALSE(mac.manager.removeStream(StreamID::null()));
    REQUIRE(mac.manager.saveAllStreams());
    CHECK(entriesOf(file).size() == 1);
}

TEST_CASE("A Stopped Sender Keeps Its Channels Through Every Retry Until It Restarts") {
    const ConfigFile file("reserved");
    const PersistedStreamConfig first = saved("First", 0);
    const PersistedStreamConfig overlapping = saved("Overlapping", 0);
    file.write(StreamConfigManager::toJSON({first, overlapping}));

    ManagerFixture mac;
    REQUIRE(mac.manager.loadSavedStreams() == SavedStatus::Read);
    REQUIRE(mac.manager.getUnloadedStreams().size() == 1);

    // Stopped over IS-05: its channels are not free for the saved stream. A
    // receiver stands in for the sender here; the reservation is the same.
    REQUIRE(mac.manager.removeStream(first.mapping.streamID, StreamManager::Removal::UntilRestarted));

    // Each trigger that retries the saved streams leaves them out.
    CHECK(mac.manager.setDeviceSampleRate(48000));
    CHECK_FALSE(mac.manager.hasStream(overlapping.mapping.streamID));
    CHECK(mac.manager.getUnloadedStreams().size() == 1);

    mac.manager.setCompatibilityProfile(CompatibilityProfileKind::AES67);
    CHECK_FALSE(mac.manager.hasStream(overlapping.mapping.streamID));
    CHECK(mac.manager.getUnloadedStreams().size() == 1);

    // Restarted at its own channels: they are still its own, and the saved
    // stream still waits.
    const StreamID restarted =
        mac.manager.createTxStream("Restarted", "239.69.1.5", 5004, 2, first.mapping);
    REQUIRE_FALSE(restarted.isNull());
    CHECK_FALSE(mac.manager.hasStream(overlapping.mapping.streamID));

    // Removed for good: the channels are free, and the saved stream takes them.
    REQUIRE(mac.manager.removeStream(restarted));
    CHECK(mac.manager.hasStream(overlapping.mapping.streamID));
    CHECK(mac.manager.getUnloadedStreams().empty());
}
