//
// TestStreamManager.cpp
// AES67 macOS Driver - Build #18
// Unit tests for StreamManager
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/StreamManager.h"
#include "NetworkEngine/PTP/PTPClock.h"
#include "NetworkEngine/StreamConfig.h"
#include "NetworkEngine/RTP/PacketBudget.h"
#include "NetworkEngine/TxSession.h"
#include "Driver/SDPParser.h"
#include "support/SdpFixture.h"
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <set>
#include <iostream>
#include <cassert>
#include <utility>

using namespace AES67;

// Test result counter


//
// Helper Functions
//

// The session and the mapping both suites start from are one fixture in the
// core's test support: two copies of it drift, and when they do the suites
// stop testing the same stream while still looking as though they do.
using AES67::TestSupport::createTestMapping;
using AES67::TestSupport::createTestSDP;

//
// SDP Session Creation Tests
//

TEST_CASE("SDP Session Creation") {
    std::cout << "Test: SDP session creation for StreamManager... ";

    SDPSession sdp = createTestSDP("Test Stream", 5004, 8, 48000);

    CHECK(sdp.sessionName == "Test Stream");
    CHECK(sdp.port == 5004);
    CHECK(sdp.numChannels == 8);
    CHECK(sdp.sampleRate == 48000);
    CHECK(sdp.connectionAddress == "239.1.1.1");

    std::cout << "PASS" << std::endl;
}

TEST_CASE("SDP Session Validation") {
    std::cout << "Test: SDP session validation... ";

    SDPSession validSDP = createTestSDP();
    CHECK(validSDP.isValid());

    // Test invalid port
    SDPSession invalidPort = createTestSDP();
    invalidPort.port = 0;
    CHECK(!invalidPort.isValid());

    // Test invalid sample rate
    SDPSession invalidSR = createTestSDP();
    invalidSR.sampleRate = 0;
    CHECK(!invalidSR.isValid());

    std::cout << "PASS" << std::endl;
}

//
// Channel Mapping Tests
//

TEST_CASE("Channel Mapping Creation") {
    std::cout << "Test: Channel mapping for streams... ";

    ChannelMapping mapping = createTestMapping(8, 16);

    CHECK(mapping.streamChannelCount == 8);
    CHECK(mapping.deviceChannelStart == 16);
    CHECK(mapping.deviceChannelCount == 8);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Channel Mapping Validation") {
    std::cout << "Test: Channel mapping validation... ";

    // Valid mapping
    ChannelMapping valid = createTestMapping(4, 0);
    CHECK(valid.isValid());

    // Invalid: device channels out of range
    ChannelMapping invalid = createTestMapping(4, 126);
    CHECK(!invalid.isValid());

    // Invalid: zero channels
    ChannelMapping zeroChannels = createTestMapping(0, 0);
    CHECK(!zeroChannels.isValid());

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Channel Mapping Overlap") {
    std::cout << "Test: Channel mapping overlap detection... ";

    // Mapping 1: channels 0-7
    ChannelMapping mapping1 = createTestMapping(8, 0);

    // Mapping 2: channels 8-15 (no overlap)
    ChannelMapping mapping2 = createTestMapping(8, 8);

    // Mapping 3: channels 4-11 (overlaps with both)
    ChannelMapping mapping3 = createTestMapping(8, 4);

    // Check bounds
    uint16_t end1 = mapping1.getDeviceChannelEnd();
    uint16_t end2 = mapping2.getDeviceChannelEnd();
    uint16_t end3 = mapping3.getDeviceChannelEnd();

    CHECK(end1 == 8);
    CHECK(end2 == 16);
    CHECK(end3 == 12);

    // Check for overlaps
    bool overlap1_2 = (mapping1.deviceChannelStart < end2 &&
                       mapping2.deviceChannelStart < end1);
    bool overlap1_3 = (mapping1.deviceChannelStart < end3 &&
                       mapping3.deviceChannelStart < end1);

    CHECK(!overlap1_2);
    CHECK(overlap1_3);

    std::cout << "PASS" << std::endl;
}

//
// Sample Rate Validation Tests
//

TEST_CASE("Sample Rate Compatibility") {
    std::cout << "Test: Sample rate compatibility... ";

    // Common AES67 sample rates
    std::vector<uint32_t> validRates = {44100, 48000, 88200, 96000, 176400, 192000, 384000};

    for (auto rate : validRates) {
        SDPSession sdp = createTestSDP("Test", 5004, 2, rate);
        CHECK(sdp.sampleRate == rate);
    }

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Sample Rate Mismatch") {
    std::cout << "Test: Sample rate mismatch detection... ";

    // Device at 48kHz
    uint32_t deviceRate = 48000;

    // Stream at same rate - OK
    SDPSession matching = createTestSDP("Match", 5004, 2, 48000);
    CHECK(matching.sampleRate == deviceRate);

    // Stream at different rate - Would need validation
    SDPSession mismatched = createTestSDP("Mismatch", 5004, 2, 96000);
    CHECK(mismatched.sampleRate != deviceRate);

    std::cout << "PASS" << std::endl;
}

//
// Stream Configuration Tests
//

TEST_CASE("Stream ID Generation") {
    std::cout << "Test: StreamID generation and uniqueness... ";

    StreamID id1 = StreamID::generate();
    StreamID id2 = StreamID::generate();
    StreamID id3 = StreamID::generate();

    CHECK(!id1.isNull());
    CHECK(!id2.isNull());
    CHECK(!id3.isNull());

    CHECK(id1 != id2);
    CHECK(id2 != id3);
    CHECK(id1 != id3);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Stream ID Comparison") {
    std::cout << "Test: StreamID comparison operators... ";

    StreamID id1 = StreamID::generate();
    StreamID id2 = id1;  // Copy
    StreamID id3 = StreamID::generate();

    CHECK(id1 == id2);
    CHECK(id1 != id3);

    // Test null ID
    StreamID null1 = StreamID::null();
    StreamID null2 = StreamID::null();
    CHECK(null1 == null2);
    CHECK(null1.isNull());

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Stream ID String Conversion") {
    std::cout << "Test: StreamID string conversion... ";

    StreamID id = StreamID::generate();
    std::string idStr = id.toString();

    CHECK(!idStr.empty());
    CHECK(idStr.length() == 36);

    // Test null ID
    StreamID nullId = StreamID::null();
    std::string nullStr = nullId.toString();
    CHECK(!nullStr.empty());

    std::cout << "PASS" << std::endl;
}

//
// Multi-Stream Configuration Tests
//

TEST_CASE("Multiple Stream Configuration") {
    std::cout << "Test: Multiple stream configuration... ";

    // Create non-overlapping mappings for three streams of 2, 4 and 8
    ChannelMapping map1 = createTestMapping(2, 0);   // Channels 0-1
    ChannelMapping map2 = createTestMapping(4, 2);   // Channels 2-5
    ChannelMapping map3 = createTestMapping(8, 6);   // Channels 6-13

    // Verify total channel usage: 2 + 4 + 8 = 14 channels
    uint16_t totalChannels = map1.deviceChannelCount +
                            map2.deviceChannelCount +
                            map3.deviceChannelCount;
    CHECK(totalChannels == 14);

    // Verify no overlaps
    CHECK(map1.getDeviceChannelEnd() == map2.deviceChannelStart);
    CHECK(map2.getDeviceChannelEnd() == map3.deviceChannelStart);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Maximum Stream Configuration") {
    std::cout << "Test: Maximum channel configuration... ";

    // Test maximum channels (128)
    SDPSession maxChannels = createTestSDP("Max Channels", 5004, 128, 48000);
    CHECK(maxChannels.numChannels == 128);

    // Test multiple streams filling 128 channels
    // 16 streams x 8 channels = 128 channels
    uint16_t streamsNeeded = 128 / 8;
    CHECK(streamsNeeded == 16);

    std::cout << "PASS" << std::endl;
}

//
// Network Configuration Tests
//

TEST_CASE("Multicast Address Validation") {
    std::cout << "Test: Multicast address validation... ";

    // Valid AES67 multicast range (239.x.x.x)
    SDPSession validMcast = createTestSDP();
    validMcast.connectionAddress = "239.1.1.1";
    CHECK(validMcast.connectionAddress.substr(0, 3) == "239");

    // Other multicast addresses
    SDPSession otherMcast = createTestSDP();
    otherMcast.connectionAddress = "224.0.0.1";
    CHECK(otherMcast.connectionAddress.substr(0, 3) == "224");

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Port Configuration") {
    std::cout << "Test: Port configuration... ";

    // Test various valid ports
    std::vector<uint16_t> validPorts = {5004, 5006, 5008, 49152, 65535};

    for (auto port : validPorts) {
        SDPSession sdp = createTestSDP("Test", port, 2, 48000);
        CHECK(sdp.port == port);
        CHECK(sdp.port > 0);
    }

    std::cout << "PASS" << std::endl;
}

//
// Encoding Configuration Tests
//

TEST_CASE("Encoding Support") {
    std::cout << "Test: Audio encoding support... ";

    SDPSession l16 = createTestSDP();
    l16.encoding = "L16";
    CHECK(l16.encoding == "L16");

    SDPSession l24 = createTestSDP();
    l24.encoding = "L24";
    CHECK(l24.encoding == "L24");

    SDPSession am824 = createTestSDP();
    am824.encoding = "AM824";
    CHECK(am824.encoding == "AM824");

    std::cout << "PASS" << std::endl;
}

//
// PTP Configuration Tests
//

TEST_CASE("PTP Domain Configuration") {
    std::cout << "Test: PTP domain configuration... ";

    // Stream with PTP domain 0 (typical for AES67)
    SDPSession withPTP = createTestSDP();
    withPTP.ptpDomain = 0;
    CHECK(withPTP.ptpDomain == 0);

    // Stream without PTP
    SDPSession noPTP = createTestSDP();
    noPTP.ptpDomain = -1;
    CHECK(noPTP.ptpDomain == -1);

    // Other domains
    SDPSession domain127 = createTestSDP();
    domain127.ptpDomain = 127;
    CHECK(domain127.ptpDomain == 127);

    std::cout << "PASS" << std::endl;
}

//
// StreamManager Validation Tests (without requiring instance creation)
//

TEST_CASE("Stream Manager Validation Helper") {
    std::cout << "Test: SDP validation for StreamManager constraints... ";

    // Test that our test SDP generation follows AES67 rules
    SDPSession validSDP = createTestSDP("Valid", 5004, 8, 48000);
    CHECK(validSDP.sampleRate > 0);
    CHECK((validSDP.numChannels > 0 && validSDP.numChannels <= 128));
    CHECK(validSDP.port > 0);

    // Test constraint: channels must not exceed 128
    SDPSession tooManyChannels = createTestSDP();
    tooManyChannels.numChannels = 256;
    CHECK(tooManyChannels.numChannels > 128);

    // Test constraint: sample rate mismatch detection
    SDPSession sr48 = createTestSDP("Test", 5004, 8, 48000);
    SDPSession sr96 = createTestSDP("Test", 5004, 8, 96000);
    CHECK(sr48.sampleRate != sr96.sampleRate);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Channel Mapper Availability") {
    std::cout << "Test: Channel mapping availability constraints... ";

    // Test max channels = 128
    ChannelMapping maxMapping = createTestMapping(128, 0);
    CHECK(maxMapping.isValid());
    CHECK(maxMapping.getDeviceChannelEnd() == 128);

    // Test overflow: start at 1, request 128 channels
    ChannelMapping overflow = createTestMapping(128, 1);
    CHECK(!overflow.isValid());

    // Test non-overlapping mappings can be detected
    ChannelMapping m1 = createTestMapping(16, 0);    // 0-15
    ChannelMapping m2 = createTestMapping(16, 16);   // 16-31
    CHECK(m1.getDeviceChannelEnd() == m2.deviceChannelStart);

    std::cout << "PASS" << std::endl;
}


//
// Auto Sink-Follow Decision Tests (RAVENNA auto_sinks_update)
//
using SFD = StreamManager::SinkFollowDecision;

TEST_CASE("Sink Follow Match And Move") {
    std::cout << "Test: sink follows a source that changed transport... ";

    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000); // 239.1.1.1
    // Same source re-announces on a new multicast/port.
    SDPSession moved = stored;
    moved.connectionAddress = "239.9.9.9";
    moved.port = 5010;
    CHECK(StreamManager::evaluateSinkFollow(stored, moved) == SFD::Follow);

    // Encoding / rate / ptime / payload changes also count as a move.
    SDPSession reEnc = stored; reEnc.encoding = "L16";
    CHECK(StreamManager::evaluateSinkFollow(stored, reEnc) == SFD::Follow);
    SDPSession reRate = stored; reRate.sampleRate = 96000;
    CHECK(StreamManager::evaluateSinkFollow(stored, reRate) == SFD::Follow);
    SDPSession rePtime = stored; rePtime.ptimeUs = 125;
    CHECK(StreamManager::evaluateSinkFollow(stored, rePtime) == SFD::Follow);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Sink Follow Unchanged Is No Op") {
    std::cout << "Test: identical re-announcement does not re-subscribe... ";
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    SDPSession same = stored; // byte-identical transport
    CHECK(StreamManager::evaluateSinkFollow(stored, same) == SFD::Unchanged);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Sink Follow Not Bound") {
    std::cout << "Test: an unrelated announcement is not this sink's source... ";

    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);

    // Different name -> not our source even if transport differs.
    SDPSession other = createTestSDP("Cam2", 6000, 8, 48000);
    CHECK(StreamManager::evaluateSinkFollow(stored, other) == SFD::NotBound);

    // Empty announced name -> never binds.
    SDPSession nameless = stored; nameless.sessionName = ""; nameless.port = 7000;
    CHECK(StreamManager::evaluateSinkFollow(stored, nameless) == SFD::NotBound);
    // Nor does the one space RFC 4566 sec 5.3 writes for "no meaningful name":
    // two sessions that both have none are not thereby the same one.
    SDPSession storedBlank = stored; storedBlank.sessionName = " ";
    SDPSession blank = nameless; blank.sessionName = " ";
    CHECK(StreamManager::evaluateSinkFollow(storedBlank, blank) == SFD::NotBound);

    // Same name but a different unicast source when both are known.
    SDPSession otherSender = stored;
    otherSender.port = 5010;
    otherSender.sourceAddress = "10.0.0.2";
    SDPSession storedWithSrc = stored; storedWithSrc.sourceAddress = "10.0.0.1";
    CHECK(StreamManager::evaluateSinkFollow(storedWithSrc, otherSender) == SFD::NotBound);

    // Same name, another host. SAP is unauthenticated multicast, so a name
    // on its own is not identity: whoever answers to it could be anybody
    // (2026-09-04 audit).
    SDPSession impostor = stored;
    impostor.port = 5010;
    impostor.connectionAddress = "239.6.6.6";
    impostor.originAddress = "192.168.1.66";
    CHECK(StreamManager::evaluateSinkFollow(stored, impostor) == SFD::NotBound);

    // An announcement that names no origin at all does not bind either, nor
    // does a stored stream that has none to compare against.
    SDPSession anonymous = impostor; anonymous.originAddress = "";
    CHECK(StreamManager::evaluateSinkFollow(stored, anonymous) == SFD::NotBound);
    SDPSession storedAnonymous = stored; storedAnonymous.originAddress = "";
    SDPSession moved = stored; moved.port = 5010;
    CHECK(StreamManager::evaluateSinkFollow(storedAnonymous, moved) == SFD::NotBound);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("Sink Follow Takes A New Source Filter From The Same Source") {
    std::cout << "Test: a sink follows its source when only the filter changed... ";
    // The receiver drops what its filter does not list, so a filter it was not
    // told about is a sender it stays deaf to.
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    stored.hearOnly("10.0.0.20");
    SDPSession wider = stored;
    wider.sourceFilters[0].sources.push_back("10.0.0.21");
    CHECK(StreamManager::evaluateSinkFollow(stored, wider) == SFD::Follow);

    // Same session, by name and o=, now sent from another address.
    SDPSession readdressed = stored;
    readdressed.hearOnly("10.0.0.35");
    CHECK(StreamManager::evaluateSinkFollow(stored, readdressed) == SFD::Follow);
    SDPSession unfiltered = stored;
    unfiltered.hearOnly("");
    CHECK(StreamManager::evaluateSinkFollow(stored, unfiltered) == SFD::Follow);
    CHECK(StreamManager::evaluateSinkFollow(stored, stored) == SFD::Unchanged);

    // A filter proves nothing about who announced it: another host's
    // description cannot point the sink at itself.
    SDPSession stranger = readdressed;
    stranger.originAddress = "10.0.0.35";
    CHECK(StreamManager::evaluateSinkFollow(stored, stranger) == SFD::NotBound);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("A Controller Points A Sink Wherever It Says") {
    std::cout << "Test: a controller's patch is not held to the sink's old source... ";
    constexpr auto kController = StreamManager::RepointTrigger::Controller;
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    stored.hearOnly("10.0.0.20");

    SDPSession elsewhere = stored;
    elsewhere.originAddress = "10.0.0.35";
    elsewhere.hearOnly("10.0.0.35");
    CHECK(StreamManager::evaluateSinkFollow(stored, elsewhere, kController) == SFD::Follow);
    elsewhere.originAddress = "";
    CHECK(StreamManager::evaluateSinkFollow(stored, elsewhere, kController) == SFD::Follow);

    // It still names one sink, and still cannot re-map its channels.
    SDPSession otherSink = elsewhere;
    otherSink.sessionName = "Cam2";
    CHECK(StreamManager::evaluateSinkFollow(stored, otherSink, kController) == SFD::NotBound);
    SDPSession wider = elsewhere;
    wider.numChannels = 16;
    CHECK(StreamManager::evaluateSinkFollow(stored, wider, kController) == SFD::ChannelCountChanged);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Sink Follow Channel Count Change") {
    std::cout << "Test: a channel-count change is not auto-followed... ";
    SDPSession stored = createTestSDP("Cam1", 5004, 8, 48000);
    SDPSession wider = stored;
    wider.connectionAddress = "239.9.9.9";
    wider.numChannels = 16; // moved AND re-widened
    CHECK(StreamManager::evaluateSinkFollow(stored, wider) == SFD::ChannelCountChanged);
    std::cout << "PASS" << std::endl;
}


TEST_CASE("Resolve Effective Dscp") {
    std::cout << "Test: per-source DSCP resolution (override vs profile)... ";

    // No override (-1) -> take the profile's value, whatever it is.
    CHECK(StreamManager::resolveEffectiveDscp(-1, 46) == 46);
    CHECK(StreamManager::resolveEffectiveDscp(-1, -1) == -1);

    // A per-source value overrides the profile, including down to 0 (CS0).
    CHECK(StreamManager::resolveEffectiveDscp(34, 46) == 34);
    CHECK(StreamManager::resolveEffectiveDscp(0, 46) == 0);

    std::cout << "PASS" << std::endl;
}

//
// Packet budget: a channel count and a packet time have to fit in one
// frame together, in both directions, before any socket opens.
//

namespace {

// The ring buffers have no default constructor, so the array is built the
// way AES67Device builds its own: one sized buffer per index.
template<size_t... Is>
auto makeRingBufferArray(size_t bufferSize, std::index_sequence<Is...>) {
    return std::array<SPSCRingBuffer<float>, sizeof...(Is)>{
        ((void)Is, SPSCRingBuffer<float>(bufferSize))...
    };
}

/// A manager with nothing started: canAddStream() reads state and opens
/// nothing, and the ring buffers behind it are only ever sized here.
struct ManagerFixture {
    // Initialised from the prvalue, since the buffers hold atomics and the
    // array can be neither moved nor copied once it exists.
    StreamManager::DeviceChannelBuffers in = makeRingBufferArray(64, std::make_index_sequence<128>{});
    StreamManager::DeviceChannelBuffers out = makeRingBufferArray(64, std::make_index_sequence<128>{});
    StreamManager manager{in, out};
};

} // namespace

TEST_CASE("A Controller's Patch Is Not The Automatic Follow It Can Be Switched Off With") {
    std::cout << "Test: setAutoSinkFollow(false) stops announcements and not a controller... ";
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);   // a test writes no configuration

    SDPSession original = createTestSDP("Controller Patch", 5004, 2, 48000);
    original.originAddress = "192.168.1.50";
    const StreamID id = fixture.manager.addStream(original);
    if (id.isNull()) {
        // No multicast on this machine (a sandbox, or Local Network refused):
        // the decision this case is about cannot be reached without a stream,
        // and asserting on a manager that holds none would assert nothing.
        std::cout << "SKIP (no stream could be added here)" << std::endl;
        return;
    }

    SDPSession moved = original;
    moved.connectionAddress = "239.69.9.9";

    fixture.manager.setAutoSinkFollow(false);
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(
              moved, StreamManager::RepointTrigger::Announcement) == 0);

    // The same move, asked for by a controller: applied, because the switch
    // is about following announcements and not about obeying IS-05.
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(
              moved, StreamManager::RepointTrigger::Controller) == 1);

    const std::vector<SDPSession> sessions = fixture.manager.getReceiveSessions();
    REQUIRE(sessions.size() == 1);
    CHECK(sessions.front().connectionAddress == "239.69.9.9");

    // Pointed at another sender's stream, the sink is that sender's: the one
    // it left cannot take it back by announcing itself again.
    SDPSession other = moved;
    other.connectionAddress = "239.69.9.10";
    other.originAddress = "192.168.1.60";
    other.hearOnly("192.168.1.60");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(
              other, StreamManager::RepointTrigger::Controller) == 1);
    fixture.manager.setAutoSinkFollow(true);
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 0);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("A Transmit Stream That Cannot Start Leaves No PTP Clock Running") {
    std::cout << "Test: a transmitter with its port taken starts no clock... ";
    PTPClockManager& clocks = PTPClockManager::getInstance();
    const auto running = [&clocks](int domain) {
        const std::vector<int> domains = clocks.getActiveDomains();
        return std::find(domains.begin(), domains.end(), domain) != domains.end();
    };
    const int domain = announcedTxSession("Probe", "239.69.8.8", 5004, 2, 48000, -1).ptpDomain;
    clocks.removeClock(domain);

    // A socket that does not share its port is what a transmitter cannot bind
    // beside.
    const int taken = ::socket(AF_INET, SOCK_DGRAM, 0);
    REQUIRE(taken >= 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    socklen_t length = sizeof(address);
    REQUIRE(::bind(taken, reinterpret_cast<sockaddr*>(&address), length) == 0);
    REQUIRE(::getsockname(taken, reinterpret_cast<sockaddr*>(&address), &length) == 0);
    const uint16_t port = ntohs(address.sin_port);

    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    fixture.manager.setPTPEnabled(true);
    fixture.manager.setIOActive(true);
    CHECK(fixture.manager.createTxStream("Port Taken", "239.69.8.8", 5004, 2,
                                         createTestMapping(2, 0), port).isNull());
    CHECK_FALSE(running(domain));
    ::close(taken);

    // The same stream with its port free starts, and then there is a clock.
    fixture.manager.setIOActive(false);
    CHECK_FALSE(fixture.manager.createTxStream("Port Free", "239.69.8.8", 5004, 2,
                                               createTestMapping(2, 0)).isNull());
    CHECK(running(domain));
    fixture.manager.removeAllStreams();
    clocks.removeClock(domain);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("A Refused Update Leaves The Stored Mapping Untouched") {
    // updateMapping() used to commit the mapper's own bookkeeping and
    // it->second.mapping before the receiver or transmitter's own
    // updateMapping had a chance to refuse the same mapping -- so a refusal
    // there left StreamManager's records naming a mapping neither RTP object
    // was actually running under. This is the gate before that one: a
    // mapping StreamChannelMapper itself refuses (declared with no channels
    // at all) must not reach either commit.
    std::cout << "Test: a mapping the mapper refuses leaves getMapping() unchanged... ";
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);

    SDPSession sdp = createTestSDP("Rollback Guard", 5004, 2, 48000);
    sdp.originAddress = "192.168.1.51";
    const StreamID id = fixture.manager.addStream(sdp);
    if (id.isNull()) {
        std::cout << "SKIP (no stream could be added here)" << std::endl;
        return;
    }

    const std::optional<ChannelMapping> before = fixture.manager.getMapping(id);
    REQUIRE(before.has_value());

    ChannelMapping invalid = *before;
    invalid.deviceChannelCount = 0;  // StreamChannelMapper::validateMapping refuses this

    CHECK_FALSE(fixture.manager.updateMapping(id, invalid));

    const std::optional<ChannelMapping> after = fixture.manager.getMapping(id);
    REQUIRE(after.has_value());
    CHECK(after->deviceChannelStart == before->deviceChannelStart);
    CHECK(after->deviceChannelCount == before->deviceChannelCount);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("An Accepted Update Commits To Both The Mapper And The Stream") {
    // The happy path through the same reordering: mapper_, the receiver or
    // transmitter, and it->second.mapping all have to agree once
    // updateMapping() returns true.
    std::cout << "Test: a valid update is visible through getMapping() afterwards... ";
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);

    SDPSession sdp = createTestSDP("Commit Guard", 5004, 2, 48000);
    sdp.originAddress = "192.168.1.52";
    const StreamID id = fixture.manager.addStream(sdp);
    if (id.isNull()) {
        std::cout << "SKIP (no stream could be added here)" << std::endl;
        return;
    }

    const std::optional<ChannelMapping> before = fixture.manager.getMapping(id);
    REQUIRE(before.has_value());

    ChannelMapping moved = *before;
    moved.deviceChannelStart = before->deviceChannelStart == 0 ? 4 : 0;

    REQUIRE(fixture.manager.updateMapping(id, moved));

    const std::optional<ChannelMapping> after = fixture.manager.getMapping(id);
    REQUIRE(after.has_value());
    CHECK(after->deviceChannelStart == moved.deviceChannelStart);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Streams With No Meaningful Name Go By Where They Listen") {
    // RFC 4566 sec 5.3 writes "s= " for those. The driver finds, removes and
    // re-points a stream by name, so two called " " would be one to it.
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);

    SDPSession first = createTestSDP(" ", 5004, 2, 48000);
    first.connectionAddress = "239.69.7.1";
    SDPSession second = first;
    second.connectionAddress = "239.69.7.2";
    REQUIRE_FALSE(fixture.manager.addStream(first).isNull());
    REQUIRE_FALSE(fixture.manager.addStream(second).isNull());

    std::set<std::string> names;
    for (const StreamInfo& info : fixture.manager.getActiveStreams()) names.insert(info.name);
    CHECK(names == std::set<std::string>{"239.69.7.1:5004", "239.69.7.2:5004"});
    for (const SDPSession& session : fixture.manager.getReceiveSessions()) {
        CHECK(names.count(session.sessionName) == 1);
    }

    // The first moves and keeps its name, so the next session found where it
    // was cannot have that one: it says who the stream is to a controller.
    SDPSession moved = first;
    moved.sessionName = "239.69.7.1:5004";
    moved.connectionAddress = "239.69.7.9";
    REQUIRE(fixture.manager.updateReceiveStreamsFromAnnouncement(
                moved, StreamManager::RepointTrigger::Controller) == 1);
    const StreamID newcomer = fixture.manager.addStream(first);
    REQUIRE_FALSE(newcomer.isNull());
    CHECK(fixture.manager.getStreamInfo(newcomer)->name == "239.69.7.1:5004 (2)");
    CHECK(fixture.manager.getMapping(newcomer)->streamName == "239.69.7.1:5004 (2)");
    const StreamID third = fixture.manager.addStream(first);
    REQUIRE_FALSE(third.isNull());
    CHECK(fixture.manager.getStreamInfo(third)->name == "239.69.7.1:5004 (3)");

    // One that has a name keeps it.
    CHECK(fixture.manager.getStreamInfo(
              fixture.manager.addStream(createTestSDP("Cam1", 5004, 2, 48000)))->name == "Cam1");
}

TEST_CASE("A Nameless Stream Follows Its Own Session And A Controller") {
    // The stream goes by a name made up here, and its sender goes on
    // announcing none. What is left to know it by is the o= line, whose user
    // name, session id and address identify a session (RFC 4566 sec 5.2).
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    const std::string name = "239.69.7.1:5004";
    const auto listensAt = [&fixture, &name] {
        const std::vector<SDPSession> sessions = fixture.manager.getReceiveSessions();
        REQUIRE(sessions.size() == 1);
        CHECK(sessions.front().sessionName == name);
        return sessions.front().connectionAddress;
    };

    SDPSession session = createTestSDP("-", 5004, 2, 48000);
    session.sessionID = 7;
    session.connectionAddress = "239.69.7.1";
    session.hearOnly("192.168.1.100");
    REQUIRE_FALSE(fixture.manager.addStream(session).isNull());

    // Again as it was, then moved, then moved again: known each time, under
    // the name it was first given.
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(session) == 0);
    SDPSession moved = session;
    moved.setDestination("239.69.7.2");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 1);
    CHECK(listensAt() == "239.69.7.2");
    moved.sessionName = " ";   // the other way to write no name
    moved.setDestination("239.69.7.3");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 1);
    CHECK(listensAt() == "239.69.7.3");

    // Another nameless session, by any part of what identifies one.
    for (const int part : {0, 1, 2}) {
        SDPSession other = moved;
        other.setDestination("239.69.7.4");
        if (part == 0) other.sessionID = 8;
        if (part == 1) other.originUsername = "studio";
        if (part == 2) other.originAddress = "192.168.1.101";
        CAPTURE(part);
        CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(other) == 0);
    }

    // A controller names the sink. Its transport file is another sender's,
    // nameless too, and from then on that is the sender to follow.
    SDPSession patched = moved;
    patched.sessionName = name;
    patched.sessionID = 9;
    patched.originAddress = "192.168.1.60";
    patched.setDestination("239.69.7.5");
    patched.hearOnly("192.168.1.60");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(
              patched, StreamManager::RepointTrigger::Controller) == 1);
    CHECK(listensAt() == "239.69.7.5");
    moved.setDestination("239.69.7.6");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(moved) == 0);
    patched.sessionName = "-";
    patched.setDestination("239.69.7.7");
    CHECK(fixture.manager.updateReceiveStreamsFromAnnouncement(patched) == 1);
    CHECK(listensAt() == "239.69.7.7");
}

TEST_CASE("Only A Made-Up Name Lets A Nameless Session In") {
    SDPSession announced = createTestSDP("-", 5010, 2, 48000);
    announced.sessionID = 7;
    SDPSession stored = announced;
    stored.port = 5004;
    for (const char* name : {"239.1.1.1:5004", "239.1.1.1:5004 (2)"}) {
        stored.sessionName = name;
        CAPTURE(name);
        CHECK(StreamManager::evaluateSinkFollow(stored, announced) == SFD::Follow);
    }
    // A stream that had a name of its own is not this session's, and neither
    // is one whose sender gives every session the id 0.
    for (const char* name : {"Cam1", "Cam1:5004", "239.1.1.1", "239.1.1.1:", "239.1.1.1:70000"}) {
        stored.sessionName = name;
        CAPTURE(name);
        CHECK(StreamManager::evaluateSinkFollow(stored, announced) == SFD::NotBound);
    }
    stored.sessionName = "239.1.1.1:5004";
    stored.sessionID = announced.sessionID = 0;
    CHECK(StreamManager::evaluateSinkFollow(stored, announced) == SFD::NotBound);
}

TEST_CASE("A Sink Saved From The Second Leg Of A Pair Follows Its Source") {
    // Files from before the parser chose the first leg of a redundant pair
    // (RFC 7104) hold the second one's port and source, and no filter list.
    const auto announced = SDPParser::parseString(
        "v=0\r\no=- 7 1 IN IP4 192.168.1.50\r\ns=Pair\r\nt=0 0\r\na=group:DUP one two\r\n"
        "m=audio 5004 RTP/AVP 97\r\nc=IN IP4 239.69.0.1/32\r\na=rtpmap:97 L24/48000/2\r\n"
        "a=source-filter: incl IN IP4 239.69.0.1 192.168.1.50\r\na=mid:one\r\n"
        "m=audio 5006 RTP/AVP 97\r\nc=IN IP4 239.69.0.2/32\r\na=rtpmap:97 L24/48000/2\r\n"
        "a=source-filter: incl IN IP4 239.69.0.2 192.168.1.51\r\na=mid:two\r\n");
    REQUIRE(announced.has_value());
    REQUIRE(announced->port == 5004);

    SDPSession stored = *announced;
    stored.port = 5006;
    stored.connectionAddress = "239.69.0.2";
    stored.sourceAddress = "192.168.1.51";
    stored.sourceFilters.clear();
    CHECK(StreamManager::evaluateSinkFollow(stored, *announced) == SFD::Follow);
}

TEST_CASE("Sixty-Four Channels Are Accepted At 125 us Under RAVENNA") {
    std::cout << "Test: 64 channels of L24 at 125 us pass validation under RAVENNA... ";
    ManagerFixture fixture;
    fixture.manager.setCompatibilityProfile(CompatibilityProfileKind::RAVENNA);

    SDPSession wide = createTestSDP("Merging Horus", 5004, 64, 48000);
    wide.ptimeUs = 125;
    wide.framecount = 0; // derive from ptime, as an SDP without a=framecount does
    std::string error;
    CHECK(fixture.manager.canAddStream(wide, /*isTransmit=*/false, &error));
    CHECK(error.empty());
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Sixty-Four Channels At A Millisecond Do Not Fit A Frame") {
    std::cout << "Test: 64 channels of L24 at 1 ms are refused with the packet time that fits... ";
    ManagerFixture fixture;
    fixture.manager.setCompatibilityProfile(CompatibilityProfileKind::RAVENNA);

    SDPSession wide = createTestSDP("Merging Horus", 5004, 64, 48000);
    wide.ptimeUs = 1000;
    wide.framecount = 0;
    std::string error;
    CHECK(!fixture.manager.canAddStream(wide, /*isTransmit=*/false, &error));
    // The message names the packet, the frame, and both ways out.
    CHECK(error.find("9228-byte packet") != std::string::npos);
    CHECK(error.find("1472") != std::string::npos);
    CHECK(error.find("up to 10 channels") != std::string::npos);
    CHECK(error.find("at most 145 us (7 samples)") != std::string::npos);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Eight Channels At 96 kHz And A Millisecond Do Not Fit Either") {
    std::cout << "Test: 8 channels of L24 at 96 kHz and 1 ms are refused (2316 bytes)... ";
    ManagerFixture fixture;
    // The device runs at the stream's rate, or the rate check fires first.
    CHECK(fixture.manager.setDeviceSampleRate(96000.0));
    // The default AES67 profile permits 96 kHz and 8 channels; the frame
    // does not permit both at 1 ms. The check is the driver's, not the
    // profile's.
    SDPSession sdp = createTestSDP("Hi-rate", 5004, 8, 96000);
    sdp.framecount = 0;
    std::string error;
    CHECK(!fixture.manager.canAddStream(sdp, /*isTransmit=*/true, &error));
    CHECK(error.find("2316-byte packet") != std::string::npos);
    CHECK(error.find("up to 5 channels") != std::string::npos);
    // Five channels at 1 ms fit, which is what AES67 -- 1 ms only -- gets
    // at 96 kHz.
    sdp.numChannels = 5;
    error.clear();
    CHECK(fixture.manager.canAddStream(sdp, /*isTransmit=*/true, &error));
    // Or halve the packet time, which AES67's profile forbids and RAVENNA's
    // allows: eight channels at 500 us are 1164 bytes.
    sdp.numChannels = 8;
    sdp.ptimeUs = 500;
    fixture.manager.setCompatibilityProfile(CompatibilityProfileKind::RAVENNA);
    error.clear();
    CHECK(fixture.manager.canAddStream(sdp, /*isTransmit=*/true, &error));
    std::cout << "PASS" << std::endl;
}

TEST_CASE("An Explicit Framecount Is What The Budget Measures") {
    std::cout << "Test: a RAVENNA framecount overrides ptime in the budget... ";
    ManagerFixture fixture;
    fixture.manager.setCompatibilityProfile(CompatibilityProfileKind::RAVENNA);
    SDPSession sdp = createTestSDP("Framecount", 5004, 64, 48000);
    sdp.ptimeUs = 1000;   // would not fit
    sdp.framecount = 6;   // does: what the packets actually hold
    std::string error;
    CHECK(fixture.manager.canAddStream(sdp, /*isTransmit=*/false, &error));
    std::cout << "PASS" << std::endl;
}

TEST_CASE("An Import That Is No Description Says Which Line Was Not") {
    const std::string path = "/tmp/aes67-streammanager-import.sdp";
    std::ofstream(path) << "v=0\r\ns=Studio A\r\nc=IN IP4 239.1.1\r\n";
    ManagerFixture fixture;
    std::string error;
    CHECK(fixture.manager.importSDPURL(path, &error).isNull());
    CHECK(error.find("is not a session description: line \"c=IN IP4 239.1.1\"") !=
          std::string::npos);
    std::filesystem::remove(path);
}

//
// Main Test Runner
//


TEST_CASE("A Transmit Stream Comes Back From Disk As A Transmitter") {
    std::cout << "Test: a saved TX stream is restored as TX, not as a receiver... ";

    // The bug this pins was silent and total: the role was read back out of
    // the announced direction, a sender announces a=recvonly because that is
    // what a reader of the description can do with it, and so every transmit
    // stream came back from streams.json as an RTPReceiver on its own transmit
    // group -- no audio out, and the channels counted against the receive
    // budget. The role is a field in the file now; this is that, end to end.
    // AES67_CONFIG_PATH names the file, not the directory holding it.
    const std::string directory = "/tmp/aes67-streammanager-roundtrip";
    const std::string file = directory + "/streams.json";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    setenv("AES67_CONFIG_PATH", file.c_str(), 1);

    StreamID created;
    {
        ManagerFixture fixture;
        ChannelMapping mapping = createTestMapping(2, 0);
        created = fixture.manager.createTxStream("Saved Sender", "239.69.3.3", 5004, 2, mapping);
        if (created.isNull()) {
            unsetenv("AES67_CONFIG_PATH");
            std::filesystem::remove_all(directory);
            std::cout << "SKIP (no transmit stream could be created here)" << std::endl;
            return;
        }
        CHECK(fixture.manager.getTransmitSessions().size() == 1);
        REQUIRE(fixture.manager.saveAllStreams());
    }

    {
        ManagerFixture restored;
        restored.manager.setAutoSave(false);
        REQUIRE(restored.manager.loadSavedStreams());

        // The whole point: on the transmit side, and only there.
        const std::vector<SDPSession> transmitting = restored.manager.getTransmitSessions();
        const std::vector<SDPSession> receiving = restored.manager.getReceiveSessions();
        CHECK(transmitting.size() == 1);
        CHECK(receiving.empty());
        if (!transmitting.empty()) {
            CHECK(transmitting.front().sessionName == "Saved Sender");
            CHECK(transmitting.front().connectionAddress == "239.69.3.3");
            CHECK(transmitting.front().numChannels == 2);
            // And what it announces is still what a reader of the description
            // can do with it, which is receive.
            CHECK(transmitting.front().direction == "recvonly");
        }
    }

    unsetenv("AES67_CONFIG_PATH");
    std::filesystem::remove_all(directory);
    std::cout << "PASS" << std::endl;
}

TEST_CASE("Sixteen Channels Go Out As Two Flows Of Eight, On Their Own Groups") {
    std::cout << "Test: createTxStreamFlows splits a wide stream and rolls back as a unit... ";
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);
    fixture.manager.setCompatibilityProfile(CompatibilityProfileKind::AES67);

    // AES67 caps a flow at eight channels, so sixteen is two flows -- the
    // splitter's whole job, and what a Dante receiver expects to see.
    ChannelMapping mapping = createTestMapping(16, 0);
    const std::vector<StreamID> flows =
        fixture.manager.createTxStreamFlows("Wide", "239.69.5.1", 5004, 16, mapping);
    if (flows.empty()) {
        std::cout << "SKIP (no transmit stream could be created here)" << std::endl;
        return;
    }

    CHECK(flows.size() == 2);
    CHECK(fixture.manager.getStreamCount() == flows.size());

    const std::vector<SDPSession> sessions = fixture.manager.getTransmitSessions();
    REQUIRE(sessions.size() == flows.size());
    for (const SDPSession& session : sessions) {
        CHECK(session.numChannels == 8);
        CHECK(session.sampleRate == 48000);
    }

    // Each flow on its own group: two flows sharing an address would be two
    // senders a receiver cannot tell apart by where they arrive.
    std::set<std::string> addresses;
    for (const SDPSession& session : sessions) addresses.insert(session.connectionAddress);
    CHECK(addresses.size() == sessions.size());
    CHECK(addresses.count("239.69.5.1") == 1);

    // Removing them frees what they held: a second identical call succeeds,
    // which it cannot do while the channels are still owned.
    for (const StreamID& id : flows) CHECK(fixture.manager.removeStream(id));
    CHECK(fixture.manager.getStreamCount() == 0);

    const std::vector<StreamID> again =
        fixture.manager.createTxStreamFlows("Wide again", "239.69.5.1", 5004, 16, mapping);
    CHECK(again.size() == 2);
    for (const StreamID& id : again) fixture.manager.removeStream(id);

    std::cout << "PASS" << std::endl;
}

TEST_CASE("The Transmit Channel Budget Refuses What Would Exceed It") {
    std::cout << "Test: setUsableTxChannelCount caps the aggregate, not one stream... ";
    ManagerFixture fixture;
    fixture.manager.setAutoSave(false);

    // Twelve channels of room: an eight-channel stream fits, and a second one
    // does not, though each on its own is well inside every other limit.
    fixture.manager.setUsableTxChannelCount(12);

    SDPSession first = createTestSDP("First Eight", 5004, 8, 48000);
    std::string error;
    CHECK(fixture.manager.canAddStream(first, /*isTransmit=*/true, &error));

    ChannelMapping mapping = createTestMapping(8, 0);
    const StreamID id = fixture.manager.createTxStream("First Eight", "239.69.6.1", 5004, 8, mapping);
    if (id.isNull()) {
        std::cout << "SKIP (no transmit stream could be created here)" << std::endl;
        return;
    }

    SDPSession second = createTestSDP("Second Eight", 5006, 8, 48000);
    error.clear();
    CHECK_FALSE(fixture.manager.canAddStream(second, /*isTransmit=*/true, &error));
    CHECK_FALSE(error.empty());   // and it says which budget, not just "no"

    // The receive side has its own room and is not touched by the transmit cap.
    SDPSession receiving = createTestSDP("Receiving Eight", 5008, 8, 48000);
    error.clear();
    CHECK(fixture.manager.canAddStream(receiving, /*isTransmit=*/false, &error));

    fixture.manager.removeStream(id);
    error.clear();
    CHECK(fixture.manager.canAddStream(second, /*isTransmit=*/true, &error));

    std::cout << "PASS" << std::endl;
}

TEST_CASE("A Nameless Stream Saved Before It Had A Name Is Given One") {
    // Files were written with the session's own "-" (RFC 8866 sec 5.3) in
    // them. No announcement and no controller can be matched to that.
    const std::string directory = "/tmp/aes67-streammanager-nameless";
    const std::string file = directory + "/streams.json";
    std::filesystem::remove_all(directory);
    std::filesystem::create_directories(directory);
    setenv("AES67_CONFIG_PATH", file.c_str(), 1);

    SDPSession saved = createTestSDP("-", 5004, 2, 48000);
    saved.originAddress = "192.168.1.50";
    saved.connectionAddress = "239.69.8.1";
    std::vector<PersistedStreamConfig> configs;
    for (uint16_t start : {0, 2}) {
        ChannelMapping mapping = createTestMapping(2, start);
        mapping.streamID = StreamID::generate();
        mapping.streamName = "-";
        configs.push_back(StreamConfigManager::createConfig(saved, mapping));
    }
    REQUIRE(StreamConfigManager().saveConfig(configs));

    ManagerFixture restored;
    restored.manager.setAutoSave(false);
    REQUIRE(restored.manager.loadSavedStreams());

    // Two were saved at one address, and they are still two.
    std::set<std::string> names;
    for (const StreamInfo& info : restored.manager.getActiveStreams()) {
        names.insert(info.name);
        CHECK(restored.manager.getMapping(info.id)->streamName == info.name);
    }
    CHECK(names == std::set<std::string>{"239.69.8.1:5004", "239.69.8.1:5004 (2)"});

    SDPSession moved = saved;
    moved.sessionName = "239.69.8.1:5004";
    moved.connectionAddress = "239.69.8.9";
    CHECK(restored.manager.updateReceiveStreamsFromAnnouncement(
              moved, StreamManager::RepointTrigger::Controller) == 1);
    std::set<std::string> addresses;
    for (const SDPSession& session : restored.manager.getReceiveSessions()) {
        addresses.insert(session.connectionAddress);
    }
    CHECK(addresses == std::set<std::string>{"239.69.8.1", "239.69.8.9"});

    unsetenv("AES67_CONFIG_PATH");
    std::filesystem::remove_all(directory);
}
