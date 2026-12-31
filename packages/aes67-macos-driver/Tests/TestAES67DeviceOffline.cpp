//
// TestAES67DeviceOffline.cpp
// AES67 macOS Driver
//
// AES67Device, without coreaudiod.
//
// The device is what the HAL loads and what nothing here had ever
// constructed: 662 lines at 18%, and the untested part is not the audio path
// -- that has its own suites -- but everything the object decides while being
// brought up. That decision-making needs an aspl::Context and nothing else,
// which a test can make: TestDeviceActivationPlugIn already does it for the
// plug-in.
//
// Initialize() is called here on purpose. It builds the streams, the RT-safe
// interface and the stream manager, and it reads the compatibility profile --
// which is what decides whether SAP, DNS-SD/RTSP and NMOS start at all. What
// it does NOT do without a network is bind anything successfully, and every
// one of those failures is a non-fatal path this exercises.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/AES67Device.h"
#include "NetworkEngine/StreamConfig.h"
#include "Profiles/CompatibilityProfile.h"
#include "Shared/CustomProperties.h"
#include "support/FakeRegistry.h"
#include "support/LoopbackSocket.h"
#include "support/OwnHome.h"
#include "support/SdpFixture.h"

#include <aspl/Context.hpp>
#include <aspl/Direction.hpp>

#include <CoreFoundation/CoreFoundation.h>

#include <atomic>
#include <cstdlib>
#include <set>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <regex>
#include <string>
#include <vector>

using namespace AES67;
using AES67::TestSupport::OwnHome;

namespace {

// A device saves its streams in the home folder.
const OwnHome everyCase("device");

std::shared_ptr<AES67Device> makeDevice() {
    auto context = std::make_shared<aspl::Context>();
    return std::make_shared<AES67Device>(context);
}

} // namespace

TEST_CASE("A Device Constructs Without A Host") {
    // aspl::Context::Host is null here: there is no coreaudiod on the other
    // end. Construction may not depend on it -- the HAL constructs the object
    // before it hands it a host, and a driver that crashes there takes the
    // audio of every application on the machine with it.
    auto device = makeDevice();
    REQUIRE(device != nullptr);
}

TEST_CASE("A Device Initialises With No Network") {
    auto device = makeDevice();

    // Every discovery surface fails to bind on a machine with no multicast
    // route, and every one of those failures is documented as non-fatal:
    // "audio still flows, only discovery is lost". This is that path, run.
    device->Initialize();

    // The streams exist afterwards, which is the half that does not depend
    // on the network at all.
    CHECK(device->GetStreamCount(aspl::Direction::Input) == 1);
    CHECK(device->GetStreamCount(aspl::Direction::Output) == 1);
}

TEST_CASE("A Device Reports The Rate And Channel Count It Was Built With") {
    auto device = makeDevice();
    device->Initialize();

    // 48 kHz is the default the device is constructed at, and what the
    // profile permits is checked elsewhere; this is the object's own answer.
    CHECK(device->GetSampleRate() == doctest::Approx(48000.0));

    const auto rates = device->GetAvailableSampleRates();
    CHECK_FALSE(rates.empty());

    // Every advertised rate has to be one a stream can actually be set to:
    // a device that lists a rate it cannot serve is one Audio MIDI Setup
    // offers and the driver then refuses.
    for (const auto& range : rates) {
        CHECK(range.mMinimum > 0.0);
        CHECK(range.mMaximum >= range.mMinimum);
    }
}

TEST_CASE("A Second Initialise Does Not Duplicate The Streams") {
    auto device = makeDevice();
    device->Initialize();
    const UInt32 inputs = device->GetStreamCount(aspl::Direction::Input);
    const UInt32 outputs = device->GetStreamCount(aspl::Direction::Output);

    // The HAL may re-initialise a device it already loaded. Doing so must not
    // leave two input streams where the machine has one input.
    device->Initialize();
    CHECK(device->GetStreamCount(aspl::Direction::Input) == inputs);
    CHECK(device->GetStreamCount(aspl::Direction::Output) == outputs);
}

TEST_CASE("A Rate The Device Does Not Support Is Refused") {
    auto device = makeDevice();
    device->Initialize();

    const Float64 before = device->GetSampleRate();

    // 47999 Hz is within a hair of 48000 and still not one of the eight:
    // the check is a 0.1 Hz tolerance around each advertised rate, not a
    // nearest-match, because serving a rate the streams are not formatted
    // for is worse than refusing it.
    CHECK(device->SetSampleRate(47999.0) == kAudioHardwareUnsupportedOperationError);
    CHECK(device->SetSampleRate(0.0) == kAudioHardwareUnsupportedOperationError);
    CHECK(device->GetSampleRate() == doctest::Approx(before));
}

TEST_CASE("Every Advertised Rate Can Actually Be Set") {
    auto device = makeDevice();
    device->Initialize();

    // The complement of the existing check that the ranges are well formed:
    // a rate this device offers Audio MIDI Setup has to be one it then
    // accepts, or the user picks it and the driver says no.
    for (const auto& range : device->GetAvailableSampleRates()) {
        CHECK(device->SetSampleRate(range.mMinimum) == kAudioHardwareNoError);
        CHECK(device->GetSampleRate() == doctest::Approx(range.mMinimum));
    }
}

TEST_CASE("The Rate Cannot Change While IO Is Running") {
    auto device = makeDevice();
    device->Initialize();

    REQUIRE(device->SetSampleRate(48000.0) == kAudioHardwareNoError);

    // startCount == 0 is the first client: this is the transition that turns
    // ioRunning_ on and starts the RTP threads.
    REQUIRE(device->StartIOImpl(1, 0) == kAudioHardwareNoError);

    // Changing the rate under a running client would reformat the streams
    // the client is already reading, so it is refused rather than applied.
    CHECK(device->SetSampleRate(96000.0) == kAudioHardwareBadObjectError);
    CHECK(device->GetSampleRate() == doctest::Approx(48000.0));

    REQUIRE(device->StopIOImpl(1, 0) == kAudioHardwareNoError);

    // And allowed again once the last client has gone.
    CHECK(device->SetSampleRate(96000.0) == kAudioHardwareNoError);
}

TEST_CASE("Starting And Stopping IO Follows The Client Count") {
    auto device = makeDevice();
    device->Initialize();

    auto input = device->GetInputStream();
    auto output = device->GetOutputStream();
    REQUIRE(input != nullptr);
    REQUIRE(output != nullptr);

    REQUIRE(device->StartIOImpl(1, 0) == kAudioHardwareNoError);
    CHECK(input->GetIsActive());
    CHECK(output->GetIsActive());

    // A second client arriving is startCount == 1, not 0: the device is
    // already running and must not repeat the transition.
    REQUIRE(device->StartIOImpl(2, 1) == kAudioHardwareNoError);
    CHECK(input->GetIsActive());

    // The first of two leaving is startCount == 1 as well, and the streams
    // stay active because a client is still there.
    REQUIRE(device->StopIOImpl(1, 1) == kAudioHardwareNoError);
    CHECK(input->GetIsActive());

    // Only the last one out deactivates them.
    REQUIRE(device->StopIOImpl(2, 0) == kAudioHardwareNoError);
    CHECK_FALSE(input->GetIsActive());
    CHECK_FALSE(output->GetIsActive());
}

TEST_CASE("Only An Advertised Buffer Size Is Accepted") {
    auto device = makeDevice();
    device->Initialize();

    const auto sizes = device->GetAvailableBufferSizes();
    REQUIRE_FALSE(sizes.empty());

    for (UInt32 size : sizes) {
        CHECK(device->SetBufferSize(size) == kAudioHardwareNoError);
        CHECK(device->GetBufferSize() == size);
    }

    // 63 sits between two advertised sizes and is not one of them. The list
    // is an exact-match list, so it is refused and the previous size stands.
    const UInt32 kept = device->GetBufferSize();
    CHECK(device->SetBufferSize(63) == kAudioHardwareUnsupportedOperationError);
    CHECK(device->SetBufferSize(0) == kAudioHardwareUnsupportedOperationError);
    CHECK(device->GetBufferSize() == kept);
}

TEST_CASE("The Device Identifies Itself The Way It Was Constructed") {
    auto device = makeDevice();

    // These three are what a client matches on to find this driver among
    // every other audio device, and DriverManager.swift looks the UID up by
    // the literal string: changing one of them silently unpairs the app
    // from the driver.
    CHECK(device->GetDeviceName() == "AES67 Device");
    CHECK(device->GetDeviceManufacturer() == "AES67 Driver");
    CHECK(device->GetDeviceUID() == "com.aes67.driver.device");

    // And they have to agree with what was handed to aspl::DeviceParameters,
    // which is what the HAL publishes -- two places, one answer.
    CHECK(device->GetName() == device->GetDeviceName());
    CHECK(device->GetManufacturer() == device->GetDeviceManufacturer());
}

TEST_CASE("Resetting The Statistics Zeroes Both Counters") {
    auto device = makeDevice();
    device->Initialize();

    // Nothing has run, so they are zero already; what this pins is that the
    // call exists, touches both directions, and leaves them readable.
    device->ResetStatistics();
    CHECK(device->GetInputUnderrunCount() == 0);
    CHECK(device->GetOutputUnderrunCount() == 0);
}

//
// The gateway: the four custom AudioObject properties ManagerApp reads. They
// are private getters registered in the constructor, so the way in is the
// same one the HAL uses -- GetPropertyData() with the custom selector, which
// falls through aspl::Object's dispatch into the registered getter.
//
namespace {

/// Queries one custom property and hands back the +1 reference its getter
/// returned, or null with the status in `status`.
CFPropertyListRef queryCustomProperty(AES67Device& device,
                                      AudioObjectPropertySelector selector,
                                      OSStatus& status) {
    const AudioObjectPropertyAddress address{
        selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};

    CFPropertyListRef value = nullptr;
    UInt32 returnedSize = 0;
    status = device.GetPropertyData(device.GetID(), 0, &address,
                                    0, nullptr, sizeof(value), &returnedSize, &value);
    return value;
}

} // namespace

TEST_CASE("The PTP Diagnostics Property Answers Before Anything Is Connected") {
    auto device = makeDevice();
    device->Initialize();

    OSStatus status = kAudioHardwareUnspecifiedError;
    CFPropertyListRef value = queryCustomProperty(
        *device, kPTPDiagnosticsPropertySelector, status);

    REQUIRE(status == kAudioHardwareNoError);
    REQUIRE(value != nullptr);
    REQUIRE(CFGetTypeID(value) == CFDictionaryGetTypeID());

    auto dict = static_cast<CFDictionaryRef>(value);

    // Every key the Swift side reads has to be present even when there is no
    // grandmaster: a missing key there reads as zero and shows as "locked".
    const auto has = [&](const char* key) {
        CFStringRef keyRef = CFStringCreateWithCString(
            kCFAllocatorDefault, key, kCFStringEncodingUTF8);
        REQUIRE(keyRef != nullptr);
        const bool found = CFDictionaryContainsKey(dict, keyRef);
        CFRelease(keyRef);
        return found;
    };
    for (const char* key : {kPTPDiagKeyIsConnected, kPTPDiagKeyIsLocked,
                            kPTPDiagKeyMasterClockID, kPTPDiagKeyClockClass,
                            kPTPDiagKeyClockAccuracy, kPTPDiagKeyOffsetNs,
                            kPTPDiagKeyCurrentDomain, kPTPDiagKeyRole,
                            kPTPDiagKeyEverWasMaster, kPTPDiagKeyHasCompetitor,
                            kPTPDiagKeyCompetitorPriority1, kPTPDiagKeyCompetitorPriority2,
                            kPTPDiagKeySyncMessagesReceived,
                            kPTPDiagKeyAnnounceMessagesReceived}) {
        INFO("key: " << key);
        CHECK(has(key));
    }
    // But for the deviation, which nothing measured has: a zero would be the
    // best there is.
    CHECK_FALSE(has(kPTPDiagKeyOffsetDeviationNs));

    CFRelease(value);
}

TEST_CASE("Test Streams Are For A Machine That Has Saved None") {
    const OwnHome home("none");
    auto device = makeDevice();
    device->Initialize();
    CHECK(device->GetStreamManager()->getStreamCount() == 2);
    CHECK(std::filesystem::exists(home.streamsPath()));
}

TEST_CASE("Test Streams Never Go Over A File That Is There") {
    // The second is a list of one stream this version cannot read; of the
    // others nothing comes either.
    const std::string noStream = "{\"version\": 1, \"streams\": [\n    {\"name\": \"Mine\"}\n  ]}";
    for (const std::string& text :
         {std::string("{\"version\": 1, \"streams\": []}"), noStream,
          std::string("{ \"streams\": [ half"), std::string()}) {
        CAPTURE(text);
        const OwnHome home("there");
        std::ofstream(home.streamsPath()) << text;
        auto device = makeDevice();
        device->Initialize();
        CHECK(device->GetStreamManager()->getStreamCount() == 0);
        std::ifstream file(home.streamsPath());
        CHECK(std::string{std::istreambuf_iterator<char>(file), {}} == text);
    }
}

namespace {

/// A device that serves the saved streams to a controller. The registry is how
/// a test learns the port of the Connection and Node APIs.
struct ServingDevice {
    explicit ServingDevice(const OwnHome& home, const std::vector<PersistedStreamConfig>& saved)
        : registry(Testing::answer("201 Created", "{}")) {
        std::ofstream(home.settings() / "compatibility_profile.json")
            << "{\"profile\": \"ravenna\"}";
        std::ofstream(home.streamsPath()) << StreamConfigManager::toJSON(saved);
        registry.onRequest = [this](const std::string& request) {
            std::smatch href;
            if (port == 0 && std::regex_search(
                    request, href, std::regex("\"href\": *\"http://[^\"]*:([0-9]+)/\""))) {
                port = static_cast<uint16_t>(std::stoi(href[1]));
            }
        };
        REQUIRE(registry.start());
        std::ofstream(home.settings() / "nmos.json")
            << "{\"enabled\": true, \"registryOverride\": \"127.0.0.1:" << registry.port() << "\"}";
        device = makeDevice();
        device->Initialize();
        registry.stop();
        REQUIRE(port != 0);
    }

    std::string get(const std::string& path) const {
        return TestSupport::askOnce(port,
                                    "GET " + path + " HTTP/1.1\r\nHost: localhost\r\n\r\n");
    }

    /// A controller's IS-05 activation of master_enable, which is what stops a
    /// sender (false) and starts it again (true).
    std::string setMasterEnable(const std::string& kind, const std::string& id,
                                bool masterEnable) const {
        const std::string body =
            std::string(R"({"master_enable":)") + (masterEnable ? "true" : "false") +
            R"(,"activation":{"mode":"activate_immediate"}})";
        return TestSupport::askOnce(
            port, "PATCH /x-nmos/connection/v1.1/single/" + kind + "/" + id +
                      "/staged HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n" +
                      "Content-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
    }

    std::string disconnect(const std::string& kind, const std::string& id) const {
        return setMasterEnable(kind, id, false);
    }

    std::string connect(const std::string& kind, const std::string& id) const {
        return setMasterEnable(kind, id, true);
    }

    /// The ids of the connection resources of one kind.
    std::vector<std::string> ids(const std::string& kind) const {
        const std::string answer = get("/x-nmos/connection/v1.1/single/" + kind + "/");
        const std::regex id("[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}");
        std::vector<std::string> found;
        for (std::sregex_iterator it(answer.begin(), answer.end(), id), end; it != end; ++it) {
            found.push_back(it->str());
        }
        return found;
    }

    Testing::FakeRegistry registry;
    std::atomic<uint16_t> port{0};
    std::shared_ptr<AES67Device> device;
};

PersistedStreamConfig savedMix(uint16_t channel, const std::string& id, bool isTransmit = false) {
    ChannelMapping mapping = TestSupport::createTestMapping(2, channel);
    mapping.streamID = StreamID(id);
    SDPSession sdp = TestSupport::createTestSDP("Mix", 5004, 2, 48000);
    if (isTransmit) sdp.connectionAddress = "239.69.7.2";
    PersistedStreamConfig config = StreamConfigManager::createConfig(sdp, mapping);
    config.isTransmit = isTransmit;
    return config;
}

const char* const kFirstId = "00000000-0000-4000-8000-000000000001";
const char* const kLastId = "ffffffff-ffff-4fff-bfff-ffffffffffff";

} // namespace

TEST_CASE("Two Sinks Of One Name Are Two Receivers") {
    const OwnHome home("twins");
    const ServingDevice served(home, {savedMix(0, kFirstId), savedMix(2, kLastId)});
    REQUIRE(served.device->GetStreamManager()->getStreamCount() == 2);

    const std::vector<std::string> ids = served.ids("receivers");
    const std::set<std::string> distinct(ids.begin(), ids.end());
    // The two streams and the four free receivers.
    CHECK(distinct.size() == 6);

    // The Node API names the same ones.
    const std::string node = served.get("/x-nmos/node/v1.3/receivers/");
    for (const std::string& id : distinct) {
        CAPTURE(id);
        CHECK(node.find(id) != std::string::npos);
    }

    // Each of them reaches its own stream: the free ones are taking nothing
    // already, and say so.
    for (const std::string& id : distinct) {
        CHECK(served.disconnect("receivers", id).find("200 OK") != std::string::npos);
    }
    CHECK(served.device->GetStreamManager()->getStreamCount() == 0);
}

TEST_CASE("A Sender With A Receiver Of Its Name Is The One Patched") {
    const OwnHome home("namesake");
    // The receiver comes first where the streams are kept by id.
    const ServingDevice served(home, {savedMix(0, kFirstId), savedMix(2, kLastId, true)});
    StreamManager& manager = *served.device->GetStreamManager();
    REQUIRE(manager.getStreamCount() == 2);

    const std::vector<std::string> senders = served.ids("senders");
    REQUIRE(senders.size() == 1);
    CHECK(served.disconnect("senders", senders.front()).find("200 OK") != std::string::npos);

    CHECK(manager.hasStream(StreamID(kFirstId)));
    CHECK_FALSE(manager.hasStream(StreamID(kLastId)));
}

TEST_CASE("A Sender A Controller Stopped Keeps Its Channels For Its Restart") {
    const OwnHome home("stopped");
    // The second saved sender wants the channels of the first, and waits.
    const ServingDevice served(home, {savedMix(2, kFirstId, true), savedMix(2, kLastId, true)});
    StreamManager& manager = *served.device->GetStreamManager();
    REQUIRE(manager.getStreamCount() == 1);
    REQUIRE(manager.getUnloadedStreams().size() == 1);

    const std::vector<std::string> senders = served.ids("senders");
    REQUIRE(senders.size() == 1);
    CHECK(served.disconnect("senders", senders.front()).find("200 OK") != std::string::npos);
    CHECK(manager.getStreamCount() == 0);
    CHECK(manager.getUnloadedStreams().size() == 1);
}

TEST_CASE("A Stopped Sender Stays Listed Through Later Requests Until It Is Started Again") {
    const OwnHome home("stopped-listed");
    const ServingDevice served(home, {savedMix(2, kFirstId, true), savedMix(2, kLastId, true)});
    REQUIRE(served.device->GetStreamManager()->getStreamCount() == 1);

    const std::vector<std::string> senders = served.ids("senders");
    REQUIRE(senders.size() == 1);
    REQUIRE(served.disconnect("senders", senders.front()).find("200 OK") != std::string::npos);

    // A controller still sees the sender it stopped, with the same id, however
    // many requests come after it.
    for (int round = 0; round < 3; ++round) {
        CAPTURE(round);
        CHECK(served.ids("senders") == senders);
        CHECK(served.ids("receivers").size() > 0);
    }
}

TEST_CASE("A Stopped Sender Starts Again On Its Own Channels After Other Requests") {
    const OwnHome home("stopped-restart");
    // The second saved sender wants the channels of the first, and waits. It
    // is named apart from the first: a stream started with the description of
    // a saved one takes that saved copy off the waiting list, as a duplicate.
    PersistedStreamConfig waiting = savedMix(2, kLastId, true);
    waiting.sdp.sessionName = "Waiting";
    const ServingDevice served(home, {savedMix(2, kFirstId, true), waiting});
    StreamManager& manager = *served.device->GetStreamManager();
    REQUIRE(manager.getStreamCount() == 1);

    const std::vector<std::string> senders = served.ids("senders");
    REQUIRE(senders.size() == 1);
    REQUIRE(served.disconnect("senders", senders.front()).find("200 OK") != std::string::npos);

    // An unrelated request in between, which used to be the one that dropped
    // the stopped sender and made its restart answer 404.
    CHECK(served.ids("receivers").size() > 0);

    CHECK(served.connect("senders", senders.front()).find("200 OK") != std::string::npos);

    // Started again on the channels it had: one stream, at device channel 2,
    // and the saved stream that waits for those channels still waits.
    const auto running = manager.getTransmitStreams();
    REQUIRE(running.size() == 1);
    const std::optional<ChannelMapping> mapping = manager.getMapping(running.front().first);
    REQUIRE(mapping.has_value());
    CHECK(mapping->deviceChannelStart == 2);
    CHECK(manager.getStreamCount() == 1);
    CHECK(manager.getUnloadedStreams().size() == 1);
    CHECK(served.ids("senders") == senders);
}

TEST_CASE("A Stopped Sender's Channels Stay Reserved Across Several Requests") {
    const OwnHome home("stopped-reserved");
    // The second saved sender wants the channels of the first, and waits.
    const ServingDevice served(home, {savedMix(2, kFirstId, true), savedMix(2, kLastId, true)});
    StreamManager& manager = *served.device->GetStreamManager();
    REQUIRE(manager.getStreamCount() == 1);

    const std::vector<std::string> senders = served.ids("senders");
    REQUIRE(senders.size() == 1);
    REQUIRE(served.disconnect("senders", senders.front()).find("200 OK") != std::string::npos);

    for (int round = 0; round < 3; ++round) {
        CAPTURE(round);
        CHECK(served.ids("senders") == senders);
        CHECK(served.ids("receivers").size() > 0);
        CHECK_FALSE(manager.hasStream(StreamID(kLastId)));
        CHECK(manager.getUnloadedStreams().size() == 1);
        // Another stream cannot take the channels while the sender is stopped.
        CHECK(manager.createTxStream("Intruder", "239.69.7.9", 5004, 2,
                                     TestSupport::createTestMapping(2, 2)).isNull());
    }
}

TEST_CASE("A Stopped Sender Whose Restart Is Refused Can Still Be Started Later") {
    const OwnHome home("stopped-refused");
    const ServingDevice served(home, {savedMix(2, kFirstId, true)});
    StreamManager& manager = *served.device->GetStreamManager();
    REQUIRE(manager.getStreamCount() == 1);

    const std::vector<std::string> senders = served.ids("senders");
    REQUIRE(senders.size() == 1);
    REQUIRE(served.disconnect("senders", senders.front()).find("200 OK") != std::string::npos);

    // Fewer output channels are allowed for a while than the sender has: it
    // cannot start, but it is not gone, and nobody else gets its channels.
    manager.setUsableTxChannelCount(1);
    CHECK(served.connect("senders", senders.front()).find("200 OK") == std::string::npos);
    CHECK(manager.getStreamCount() == 0);
    CHECK(served.ids("senders") == senders);

    manager.setUsableTxChannelCount(128);
    CHECK(manager.createTxStream("Intruder", "239.69.7.9", 5004, 2,
                                 TestSupport::createTestMapping(2, 2)).isNull());
    CHECK(served.connect("senders", senders.front()).find("200 OK") != std::string::npos);
    const auto running = manager.getTransmitStreams();
    REQUIRE(running.size() == 1);
    const std::optional<ChannelMapping> mapping = manager.getMapping(running.front().first);
    REQUIRE(mapping.has_value());
    CHECK(mapping->deviceChannelStart == 2);
}

TEST_CASE("A Reserved Stream Removed For Good Frees Its Channels") {
    // Calls StreamManager::removeStream directly: the device has no path to
    // ForGood for a stopped sender yet, so this proves the manager side only.
    const OwnHome home("stopped-for-good");
    // The second saved sender wants the channels of the first, and waits.
    const ServingDevice served(home, {savedMix(2, kFirstId, true), savedMix(2, kLastId, true)});
    StreamManager& manager = *served.device->GetStreamManager();
    REQUIRE(manager.getStreamCount() == 1);

    const std::vector<std::string> senders = served.ids("senders");
    REQUIRE(senders.size() == 1);
    REQUIRE(served.disconnect("senders", senders.front()).find("200 OK") != std::string::npos);
    REQUIRE(manager.getUnloadedStreams().size() == 1);
    CHECK_FALSE(manager.hasStream(StreamID(kLastId)));

    // Removed for good: the channels go to the saved stream that waits for them.
    REQUIRE(manager.removeStream(StreamID(kFirstId), StreamManager::Removal::ForGood));
    CHECK(manager.hasStream(StreamID(kLastId)));
    CHECK(manager.getUnloadedStreams().empty());
}

TEST_CASE("The Saved Streams Are There Before A Controller Can Reach The Device") {
    // The registry is told where the device is while it still starts, and a
    // controller that asks then has to find the streams. One that patched a
    // stream before they were read had it saved over them.
    const OwnHome home("controller");
    std::ofstream(home.settings() / "compatibility_profile.json") << "{\"profile\": \"ravenna\"}";
    std::vector<PersistedStreamConfig> saved;
    for (const uint16_t channel : {0, 2, 4}) {
        saved.push_back(StreamConfigManager::createConfig(
            TestSupport::createTestSDP("Saved " + std::to_string(channel), 5004, 2, 48000),
            TestSupport::createTestMapping(2, channel)));
    }
    std::ofstream(home.streamsPath()) << StreamConfigManager::toJSON(saved);

    Testing::FakeRegistry registry(Testing::answer("201 Created", "{}"));
    uint16_t port = 0;
    const auto receivers = [&port] {
        return TestSupport::askOnce(port,
                                    "GET /x-nmos/connection/v1.1/single/receivers/ HTTP/1.1\r\n"
                                    "Host: localhost\r\n\r\n");
    };
    std::string first;
    registry.onRequest = [&](const std::string& request) {
        std::smatch href;
        if (port != 0 ||
            !std::regex_search(request, href, std::regex("\"href\": *\"http://[^\"]*:([0-9]+)/\""))) {
            return;
        }
        port = static_cast<uint16_t>(std::stoi(href[1]));
        first = receivers();
    };
    REQUIRE(registry.start());
    std::ofstream(home.settings() / "nmos.json")
        << "{\"enabled\": true, \"registryOverride\": \"127.0.0.1:" << registry.port() << "\"}";

    auto device = makeDevice();
    device->Initialize();
    registry.stop();
    REQUIRE(port != 0);
    CHECK(device->GetStreamManager()->getStreamCount() == saved.size());
    CHECK(first.find("200 OK") != std::string::npos);
    CHECK(first == receivers());
}

TEST_CASE("The Diagnostics Property Answers Before Initialize Too") {
    auto device = makeDevice();

    // Registered in the constructor, queried before streamManager_ exists:
    // the getter's own null guard is what keeps the HAL from reading a
    // half-built device, and this is that path.
    OSStatus status = kAudioHardwareUnspecifiedError;
    CFPropertyListRef value = queryCustomProperty(
        *device, kPTPDiagnosticsPropertySelector, status);

    REQUIRE(status == kAudioHardwareNoError);
    REQUIRE(value != nullptr);
    CHECK(CFGetTypeID(value) == CFDictionaryGetTypeID());
    CFRelease(value);
}

TEST_CASE("The Three List Properties Answer With An Array, Whatever Is On The Network") {
    auto device = makeDevice();
    device->Initialize();

    // Sessions, PTP peers and RTCP reporters. What is checked is that each
    // answers with an array of dictionaries rather than a null the app would
    // have to special-case -- not that the array is empty.
    //
    // Initialize() starts the SAP listener, the PTP peer observer and the
    // RTCP monitor (AES67Device.cpp:333, :684, :696), so on a segment with an
    // AES67 or Dante device on it these lists fill up on their own, and a
    // case that asserted zero would be asserting that the machine running the
    // tests is alone on its network.
    for (AudioObjectPropertySelector selector : {kDiscoveredSessionsPropertySelector,
                                                 kPtpPeersPropertySelector,
                                                 kRtcpReceiversPropertySelector}) {
        OSStatus status = kAudioHardwareUnspecifiedError;
        CFPropertyListRef value = queryCustomProperty(*device, selector, status);

        REQUIRE(status == kAudioHardwareNoError);
        REQUIRE(value != nullptr);
        REQUIRE(CFGetTypeID(value) == CFArrayGetTypeID());

        auto array = static_cast<CFArrayRef>(value);
        const CFIndex count = CFArrayGetCount(array);
        CHECK(count >= 0);
        for (CFIndex i = 0; i < count; ++i) {
            // Whatever was heard, it is published as a dictionary: an array
            // with anything else in it is one the Swift side cannot read.
            INFO("selector: " << selector << " element: " << i);
            CHECK(CFGetTypeID(CFArrayGetValueAtIndex(array, i)) == CFDictionaryGetTypeID());
        }
        CFRelease(value);
    }
}

TEST_CASE("A Selector Nobody Registered Is Not Answered") {
    auto device = makeDevice();
    device->Initialize();

    // The complement of the four above: the dispatch has to reject a
    // selector it does not know rather than return a stale one.
    OSStatus status = kAudioHardwareNoError;
    CFPropertyListRef value = queryCustomProperty(*device, 0x61363700, status);

    CHECK(status == kAudioHardwareUnknownPropertyError);
    CHECK(value == nullptr);
}
