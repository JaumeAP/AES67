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
#include "Profiles/CompatibilityProfile.h"
#include "Shared/CustomProperties.h"

#include <aspl/Context.hpp>
#include <aspl/Direction.hpp>

#include <CoreFoundation/CoreFoundation.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>

using namespace AES67;

namespace {

/// A home folder of its own, for as long as it lives. A device saves its
/// streams under it, and may not do that over those of whoever runs the tests.
class OwnHome {
public:
    explicit OwnHome(const std::string& name) : home_("/tmp/aes67-test-home-" + name) {
        if (const char* before = std::getenv("HOME")) before_ = before;
        std::filesystem::remove_all(home_);
        std::filesystem::create_directories(home_ + "/Library/Application Support/AES67Driver");
        setenv("HOME", home_.c_str(), 1);
    }
    ~OwnHome() {
        setenv("HOME", before_.c_str(), 1);
        std::error_code ignored;
        std::filesystem::remove_all(home_, ignored);
    }
    OwnHome(const OwnHome&) = delete;
    OwnHome& operator=(const OwnHome&) = delete;

    std::string streamsPath() const {
        return home_ + "/Library/Application Support/AES67Driver/streams.json";
    }

private:
    std::string home_;
    std::string before_;
};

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
                            kPTPDiagKeyAnnounceMessagesReceived,
                            kPTPDiagKeyWaitingStreams}) {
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

TEST_CASE("The Diagnostics Property Names The Streams That Wait For The Lock") {
    // PTP off is the default: it is asked for with the setting, as anybody
    // would. No clock is there to lock on, so what waits goes on waiting.
    const OwnHome home("waiting");
    auto device = makeDevice();
    device->Initialize();
    StreamManager& manager = *device->GetStreamManager();
    const auto waiting = [&] {
        OSStatus status = kAudioHardwareUnspecifiedError;
        CFPropertyListRef value =
            queryCustomProperty(*device, kPTPDiagnosticsPropertySelector, status);
        REQUIRE(value != nullptr);
        CFStringRef key = CFStringCreateWithCString(kCFAllocatorDefault, kPTPDiagKeyWaitingStreams,
                                                    kCFStringEncodingUTF8);
        const void* names = CFDictionaryGetValue(static_cast<CFDictionaryRef>(value), key);
        REQUIRE(names != nullptr);
        REQUIRE(CFGetTypeID(names) == CFArrayGetTypeID());
        const CFIndex count = CFArrayGetCount(static_cast<CFArrayRef>(names));
        bool named = false;
        for (CFIndex i = 0; i < count; ++i) {
            named = named || CFStringCompare(static_cast<CFStringRef>(CFArrayGetValueAtIndex(
                                                 static_cast<CFArrayRef>(names), i)),
                                             CFSTR("Late"), 0) == kCFCompareEqualTo;
        }
        CFRelease(key);
        CFRelease(value);
        return named ? count : -count;
    };
    CHECK(waiting() == 0);

    manager.removeAllStreams();
    manager.setRequirePTPLock(true);
    manager.setPTPEnabled(true);
    SDPSession late;
    late.sessionName = "Late";
    late.connectionAddress = "239.69.4.1";
    late.port = 5004;
    late.numChannels = 2;
    late.sampleRate = 48000;
    late.encoding = "L24";
    late.payloadType = 97;
    late.ptimeUs = 1000;
    late.framecount = 48;
    const StreamID id = manager.addStream(late);
    REQUIRE_FALSE(id.isNull());
    CHECK(waiting() == 1);
    CHECK(manager.removeStream(id));
    CHECK(waiting() == 0);
    manager.setPTPEnabled(false);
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
