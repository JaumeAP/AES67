//
// TestSDPParser.cpp
// AES67 macOS Driver - Build #4
// Unit tests for SDP Parser
//

#include "Driver/SDPParser.h"
#include "NetworkEngine/RTP/RTPHeader.h"
#include <iostream>
#include <fstream>
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <string>
#include <sstream>
#include <vector>
#include <cstdio>
#include <cstdlib>

namespace AES67 {
namespace Tests {

TEST_CASE("Basic SDP Parsing") {
    std::cout << "Test: Basic SDP Parsing... ";

    std::string sdp = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=Test Stream
i=8 Channel Test
t=0 0
m=audio 5004 RTP/AVP 96
c=IN IP4 239.69.83.171/32
a=rtpmap:96 L24/48000/8
a=ptime:1
a=framecount:48
)";

    auto session = SDPParser::parseString(sdp);
    CHECK(session.has_value());;
    CHECK(session->sessionName == "Test Stream");;
    CHECK(session->sessionInfo == "8 Channel Test");;
    CHECK(session->connectionAddress == "239.69.83.171");;
    CHECK(session->port == 5004);;
    CHECK(session->sampleRate == 48000);;
    CHECK(session->numChannels == 8);;
    CHECK(session->encoding == "L24");;
    CHECK(session->ptimeUs == 1000);;
    CHECK(session->framecount == 48);;

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Riedel Compatible SDP") {
    std::cout << "Test: Riedel Artist SDP Parsing... ";

    std::string sdp = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=Riedel Artist IFB
i=Intercom Feed Back 8 Channels
t=0 0
a=clock-domain:PTPv2 0
a=recvonly
m=audio 5004 RTP/AVP 96
c=IN IP4 239.69.83.171/32
a=rtpmap:96 L24/48000/8
a=ptime:1
a=framecount:48
a=source-filter: incl IN IP4 239.69.83.171 192.168.1.100
a=ts-refclk:ptp=IEEE1588-2008:00-1B-21-AC-B5-4F:domain-nmbr=0
a=mediaclk:direct=0
)";

    auto session = SDPParser::parseString(sdp);
    CHECK(session.has_value());;
    CHECK(session->sessionName == "Riedel Artist IFB");;
    CHECK(session->ptpDomain == 0);;
    CHECK(session->ptpMasterMAC == "00-1B-21-AC-B5-4F");;
    CHECK(session->sourceAddress == "192.168.1.100");;

    std::cout << "✓ PASSED\n";
}

TEST_CASE("L16 Encoding") {
    std::cout << "Test: L16 Encoding... ";

    std::string sdp = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=L16 Test
t=0 0
m=audio 5004 RTP/AVP 96
c=IN IP4 239.69.83.1/32
a=rtpmap:96 L16/48000/2
a=ptime:1
)";

    auto session = SDPParser::parseString(sdp);
    CHECK(session.has_value());;
    CHECK(session->encoding == "L16");;
    CHECK(session->numChannels == 2);;

    std::cout << "✓ PASSED\n";
}

TEST_CASE("High Sample Rates") {
    std::cout << "Test: High Sample Rates (96kHz, 192kHz)... ";

    // Test 96kHz
    std::string sdp96 = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=96kHz Test
t=0 0
m=audio 5004 RTP/AVP 96
c=IN IP4 239.69.83.1/32
a=rtpmap:96 L24/96000/8
a=ptime:0.5
a=framecount:48
)";

    auto session96 = SDPParser::parseString(sdp96);
    CHECK(session96.has_value());;
    CHECK(session96->sampleRate == 96000);;
    // a=ptime:0.5 — sub-millisecond, and legal SDP. This used to parse to
    // zero: ptime was held as integer milliseconds and read with stoul,
    // which stops at the decimal point. The test file has carried these
    // fractional values since before that was noticed, but only ever
    // asserted the sample rate.
    CHECK(session96->ptimeUs == 500);;

    // Test 192kHz
    std::string sdp192 = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=192kHz Test
t=0 0
m=audio 5004 RTP/AVP 96
c=IN IP4 239.69.83.1/32
a=rtpmap:96 L24/192000/8
a=ptime:0.25
a=framecount:48
)";

    auto session192 = SDPParser::parseString(sdp192);
    CHECK(session192.has_value());;
    CHECK(session192->sampleRate == 192000);;
    CHECK(session192->ptimeUs == 250);;

    // ST 2110-30 Levels B and C run at 125 us — the value this driver's
    // transmitter can now express, and the reason packet time is held in
    // microseconds at all.
    std::string sdp125 = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=125us Test
t=0 0
m=audio 5004 RTP/AVP 96
c=IN IP4 239.69.83.1/32
a=rtpmap:96 L24/48000/8
a=ptime:0.125
a=framecount:6
)";
    auto session125 = SDPParser::parseString(sdp125);
    CHECK(session125.has_value());;
    CHECK(session125->ptimeUs == 125);;

    // Round trip: a fractional packet time must survive being written back
    // out as SDP, not be rounded to "0" or "1".
    std::string regenerated = SDPParser::generate(*session125);
    CHECK(regenerated.find("a=ptime:0.125") != std::string::npos);;
    auto reparsed = SDPParser::parseString(regenerated);
    CHECK(reparsed.has_value());;
    CHECK(reparsed->ptimeUs == 125);;

    // A whole millisecond must still be written the plain way every other
    // implementation writes it, not as "1.000".
    auto whole = SDPParser::parseString(sdp96);
    CHECK(whole.has_value());;
    whole->ptimeUs = 1000;
    CHECK(SDPParser::generate(*whole).find("a=ptime:1\r\n") != std::string::npos);;

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Multi Channel Configurations") {
    std::cout << "Test: Multi-Channel Configurations... ";

    // Test 64 channels
    std::string sdp64 = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=64 Channel Test
t=0 0
m=audio 5004 RTP/AVP 96
c=IN IP4 239.69.83.1/32
a=rtpmap:96 L24/48000/64
a=ptime:1
)";

    auto session64 = SDPParser::parseString(sdp64);
    CHECK(session64.has_value());;
    CHECK(session64->numChannels == 64);;

    std::cout << "✓ PASSED\n";
}

TEST_CASE("SDP Generation") {
    std::cout << "Test: SDP Generation... ";

    SDPSession session;
    session.sessionName = "Generated Stream";
    session.sessionInfo = "Test Description";
    session.originAddress = "192.168.1.200";
    session.connectionAddress = "239.69.100.1";
    session.port = 5008;
    session.sampleRate = 48000;
    session.numChannels = 8;
    session.encoding = "L24";
    session.ptimeUs = 1000;
    session.framecount = 48;
    session.ptpDomain = 0;

    std::string generated = SDPParser::generate(session);
    CHECK(!generated.empty());;

    // The origin line in RFC 4566's order: nettype "IN" before addrtype
    // "IP4", then the address. The defaults were the other way round, and
    // only a session built here rather than parsed showed it.
    CHECK((generated.rfind("o=- ", 0) == 0 || generated.find("\no=- ") != std::string::npos));
    CHECK(generated.find(" IN IP4 192.168.1.200\r\n") != std::string::npos);
    CHECK(generated.find("IP4 IN") == std::string::npos);

    // The connection address twice: once at session level and once inside the
    // media description. RFC 4566 sec 5.7 allows both and lets the per-media
    // line override, and readers are split on which one they look at -- the
    // AMWA IS-05 suite reads only the media section, most AES67 gear only the
    // session level. Written once, one of the two found nothing.
    const size_t sessionLevel = generated.find("c=IN IP4 239.69.100.1");
    CHECK(sessionLevel != std::string::npos);
    const size_t mediaLine = generated.find("m=audio ");
    CHECK(mediaLine != std::string::npos);
    CHECK(sessionLevel < mediaLine);
    CHECK(generated.find("c=IN IP4 239.69.100.1", mediaLine) != std::string::npos);

    // Verify it can be parsed back
    auto reparsed = SDPParser::parseString(generated);
    CHECK(reparsed.has_value());;
    CHECK(reparsed->sessionName == session.sessionName);;
    CHECK(reparsed->connectionAddress == session.connectionAddress);;
    CHECK(reparsed->port == session.port);;

    std::cout << "✓ PASSED\n";
}

TEST_CASE("PTP Traceable Ref Clock") {
    std::cout << "Test: PTP traceable ts-refclk (RFC 7273)... ";

    // Parse the traceable form: no gmid, no domain pinned.
    std::string sdp = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=Traceable GM
t=0 0
m=audio 5004 RTP/AVP 97
c=IN IP4 239.69.83.1/32
a=rtpmap:97 L24/48000/8
a=ptime:1
a=ts-refclk:ptp=IEEE1588-2008:traceable
a=mediaclk:direct=0
)";
    auto session = SDPParser::parseString(sdp);
    CHECK(session.has_value());;
    CHECK(session->ptpTraceable);;
    CHECK(session->ptpMasterMAC.empty());;

    // Regenerate: must emit the traceable form, not a named grandmaster.
    std::string gen = SDPParser::generate(*session);
    CHECK(gen.find("a=ts-refclk:ptp=IEEE1588-2008:traceable") != std::string::npos);;
    CHECK(gen.find("domain-nmbr=") == std::string::npos);;

    // And it round-trips back to traceable.
    auto reparsed = SDPParser::parseString(gen);
    CHECK(reparsed.has_value());;
    CHECK(reparsed->ptpTraceable);;

    // A named grandmaster still generates the gmid+domain form (traceable
    // false), and traceable takes precedence when both are somehow set.
    SDPSession named;
    named.sessionName = "Named GM";
    named.originAddress = "192.168.1.200";
    named.connectionAddress = "239.69.100.1";
    named.port = 5008;
    named.encoding = "L24";
    named.ptpDomain = 0;
    named.ptpMasterMAC = "00-1B-21-AC-B5-4F";
    std::string namedGen = SDPParser::generate(named);
    CHECK(namedGen.find("00-1B-21-AC-B5-4F") != std::string::npos);;
    CHECK(namedGen.find("traceable") == std::string::npos);;

    std::cout << "✓ PASSED\n";
}

TEST_CASE("Bare Domain Ref Clock") {
    std::cout << "Test: RFC 7273 bare-domain ts-refclk (aes67-linux-daemon form)... ";
    // The daemon emits ptp=IEEE1588-2008:<gmid>:<domain> — a bare number, not
    // ":domain-nmbr=". This must parse (it used to reject the whole SDP).
    std::string sdp = R"(v=0
o=- 1 1 IN IP4 192.168.1.50
s=daemon
t=0 0
m=audio 5004 RTP/AVP 98
c=IN IP4 239.69.83.10/32
a=rtpmap:98 L24/48000/8
a=ptime:1
a=ts-refclk:ptp=IEEE1588-2008:00-11-22-33-44-55-66-77:0
)";
    auto session = SDPParser::parseString(sdp);
    CHECK(session.has_value());;
    CHECK(session->ptpDomain == 0);;
    CHECK(session->ptpMasterMAC == "00-11-22-33-44-55-66-77");;

    // Non-zero bare domain too.
    std::string sdp9 = R"(v=0
o=- 1 1 IN IP4 192.168.1.50
s=daemon
t=0 0
m=audio 5004 RTP/AVP 98
c=IN IP4 239.69.83.10/32
a=rtpmap:98 L24/48000/8
a=ptime:1
a=ts-refclk:ptp=IEEE1588-2008:00-1B-21-AC-B5-4F:9
)";
    auto s9 = SDPParser::parseString(sdp9);
    CHECK(s9.has_value());;
    CHECK(s9->ptpDomain == 9);;

    // The domain-nmbr= variant must still work.
    std::string sdpN = R"(v=0
o=- 1 1 IN IP4 192.168.1.50
s=daemon
t=0 0
m=audio 5004 RTP/AVP 98
c=IN IP4 239.69.83.10/32
a=rtpmap:98 L24/48000/8
a=ptime:1
a=ts-refclk:ptp=IEEE1588-2008:00-1B-21-AC-B5-4F:domain-nmbr=3
)";
    auto sN = SDPParser::parseString(sdpN);
    CHECK((sN.has_value() && sN->ptpDomain == 3));

    // And what we write is the bare form: Dante Controller reads the domain
    // with Integer.parseInt, and "domain-nmbr=0" is not a number to it.
    SDPSession ours;
    ours.sessionName = "ours";
    ours.originAddress = "192.168.1.60";
    ours.connectionAddress = "239.69.83.20";
    ours.port = 5004;
    ours.ptpMasterMAC = "00-60-2B-FF-FE-11-22-33";
    ours.ptpDomain = 0;
    const std::string gen = SDPParser::generate(ours);
    CHECK(gen.find("a=ts-refclk:ptp=IEEE1588-2008:00-60-2B-FF-FE-11-22-33:0\r\n") != std::string::npos);
    CHECK(gen.find("domain-nmbr=") == std::string::npos);
    auto back = SDPParser::parseString(gen);
    CHECK((back.has_value() && back->ptpDomain == 0 && back->ptpMasterMAC == ours.ptpMasterMAC));

    std::cout << "\u2713 PASSED\n";
}

TEST_CASE("Invalid SDP") {
    std::cout << "Test: Invalid SDP Handling... ";

    // Empty SDP
    auto empty = SDPParser::parseString("");
    CHECK(!empty.has_value());;

    // Missing required fields
    std::string incomplete = R"(v=0
s=Incomplete
)";
    auto inc = SDPParser::parseString(incomplete);
    CHECK(!inc.has_value());;

    std::cout << "✓ PASSED\n";
}

TEST_CASE("File Operations") {
    std::cout << "Test: File Operations... ";

    // Create test SDP file
    std::string testPath = "test_aes67_tmp.sdp"; // CWD, not /tmp (portable / sandbox-safe)
    std::string sdp = R"(v=0
o=- 1729346400 0 IN IP4 192.168.1.100
s=File Test
t=0 0
m=audio 5004 RTP/AVP 96
c=IN IP4 239.69.83.1/32
a=rtpmap:96 L24/48000/8
)";

    // Write test file
    std::ofstream out(testPath);
    out << sdp;
    out.close();

    // Parse from file
    auto session = SDPParser::parseFile(testPath);
    CHECK(session.has_value());;
    CHECK(session->sessionName == "File Test");;

    // Cleanup
    std::remove(testPath.c_str());

    std::cout << "✓ PASSED\n";
}

// runAllTests() and main() are gone: doctest registers every TEST_CASE above
// and provides the runner via DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN.

} // namespace Tests
} // namespace AES67

namespace AES67 {
namespace Tests {
TEST_CASE("Generated SDP states the PTP clock domain") {
    // RAVENNA's a=clock-domain, which the AES67 Linux daemon writes and this
    // generator used to leave out: with ts-refclk in its traceable form no
    // domain is pinned anywhere else in the session.
    SDPSession session;
    session.sessionName = "Domain";
    session.originAddress = "192.168.1.50";
    session.connectionAddress = "239.1.0.1";
    session.ptpDomain = 109;
    session.ptpTraceable = true;

    const std::string sdp = SDPParser::generate(session);
    CHECK(sdp.find("a=clock-domain:PTPv2 109\r\n") != std::string::npos);

    SUBCASE("and does not repeat one the parsed session already carried") {
        const auto parsed = SDPParser::parseString(sdp);
        REQUIRE(parsed.has_value());
        const std::string again = SDPParser::generate(*parsed);
        const auto first = again.find("a=clock-domain:");
        REQUIRE(first != std::string::npos);
        CHECK(again.find("a=clock-domain:", first + 1) == std::string::npos);
    }

    SUBCASE("and states none when the session has no PTP domain") {
        session.ptpDomain = -1;
        CHECK(SDPParser::generate(session).find("a=clock-domain:") == std::string::npos);
    }
}

// ===========================================================================
// The parts of SDPParser nothing reached: the validation report, the file
// ends, the session builders, and the refusal paths in parseString.
// ===========================================================================

TEST_CASE("The validation report names every missing field, not just the first") {
    SDPSession session;
    session.sessionName.clear();
    session.connectionAddress.clear();
    session.port = 0;
    session.encoding = "MP3";
    session.sampleRate = 0;
    session.numChannels = 0;

    const auto errors = session.getValidationErrors();
    CHECK_FALSE(session.isValid());
    REQUIRE(errors.size() == 6);
    CHECK(errors[0] == "Session name (s=) is required");
    CHECK(errors[1] == "Connection address (c=) is required");
    CHECK(errors[2] == "Port must be non-zero");
    CHECK(errors[3] == "Invalid encoding: MP3");
    CHECK(errors[4] == "Sample rate must be non-zero");
    CHECK(errors[5] == "Channel count must be non-zero");
}

TEST_CASE("The three AES67 encodings pass validation and nothing else does") {
    SDPSession session;
    session.sessionName = "Studio A";
    session.connectionAddress = "239.69.0.1";

    for (const std::string& encoding : {"L16", "L24", "AM824"}) {
        session.encoding = encoding;
        CHECK(session.isValid());
    }

    session.encoding = "L32";
    CHECK_FALSE(session.isValid());
    session.encoding.clear();
    CHECK_FALSE(session.isValid());
}

TEST_CASE("validate reports through the vector it was handed, or through neither") {
    SDPSession good;
    good.sessionName = "Studio A";
    good.connectionAddress = "239.69.0.1";

    std::vector<std::string> errors{"stale entry"};
    CHECK(SDPParser::validate(good, &errors));
    CHECK(errors.empty());          // the vector is replaced, not appended to
    CHECK(SDPParser::validate(good));   // and the pointer is optional

    SDPSession bad;                 // no session name, no connection address
    CHECK_FALSE(SDPParser::validate(bad, &errors));
    CHECK(errors.size() == 2);
    CHECK_FALSE(SDPParser::validate(bad));
}

TEST_CASE("A file that is not there parses to nothing") {
    CHECK_FALSE(SDPParser::parseFile("/nonexistent-directory-aes67/stream.sdp").has_value());
}

TEST_CASE("A session written to a file parses back out of it") {
    const std::string path =
        std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp") +
        "/aes67_test_roundtrip.sdp";
    (void)std::remove(path.c_str());

    const SDPSession original = SDPParser::createDefaultTxSession(
        "Studio A", "192.168.1.100", "239.69.83.171", 5004, 8, 48000, "L24");
    REQUIRE(SDPParser::writeFile(original, path));

    const auto parsed = SDPParser::parseFile(path);
    REQUIRE(parsed.has_value());
    CHECK(parsed->sessionName == "Studio A");
    CHECK(parsed->connectionAddress == "239.69.83.171");
    CHECK(parsed->port == 5004);
    CHECK(parsed->encoding == "L24");
    CHECK(parsed->sampleRate == 48000);
    CHECK(parsed->numChannels == 8);

    (void)std::remove(path.c_str());
}

TEST_CASE("A file that cannot be opened for writing is reported, not thrown") {
    const SDPSession session = SDPParser::createDefaultTxSession(
        "Studio A", "192.168.1.100", "239.69.83.171", 5004, 2, 48000);
    CHECK_FALSE(SDPParser::writeFile(session, "/nonexistent-directory-aes67/stream.sdp"));
}

TEST_CASE("A default transmit session is complete enough to be valid") {
    const SDPSession session = SDPParser::createDefaultTxSession(
        "Studio A", "192.168.1.100", "239.69.83.171", 5004, 8, 96000, "L16");

    CHECK(session.isValid());
    CHECK(session.sessionName == "Studio A");
    CHECK(session.sessionInfo == "AES67 Stream");
    CHECK(session.sessionVersion == 0);
    CHECK(session.sessionID != 0);
    CHECK(session.originUsername == "-");
    CHECK(session.originAddress == "192.168.1.100");
    CHECK(session.originNetworkType == "IN");
    CHECK(session.originAddressType == "IP4");
    CHECK(session.connectionAddress == "239.69.83.171");
    CHECK(session.ttl == 32);
    CHECK(session.timeStart == 0);
    CHECK(session.timeStop == 0);
    CHECK(session.mediaType == "audio");
    CHECK(session.port == 5004);
    CHECK(session.transport == "RTP/AVP");
    CHECK(session.encoding == "L16");
    CHECK(session.sampleRate == 96000);
    CHECK(session.numChannels == 8);
    CHECK(session.direction == "sendonly");
    CHECK(session.sourceAddress == "192.168.1.100");
    CHECK(session.ptpDomain == 0);
    CHECK(session.mediaClockType == "direct=0");

    // 1 ms packets, and the frame count that goes with them at this rate.
    CHECK(session.ptimeUs == 1000);
    CHECK(session.framecount == 96);
}

TEST_CASE("The default transmit session's payload type follows its encoding") {
    const SDPSession wide = SDPParser::createDefaultTxSession(
        "A", "192.168.1.100", "239.69.0.1", 5004, 2, 48000, "L24");
    const SDPSession narrow = SDPParser::createDefaultTxSession(
        "A", "192.168.1.100", "239.69.0.1", 5004, 2, 48000, "L16");

    CHECK(wide.payloadType == RTP::payloadTypeFor("L24"));
    CHECK(narrow.payloadType == RTP::payloadTypeFor("L16"));
}

TEST_CASE("A session becomes the stream description the engine works from") {
    SDPSession session = SDPParser::createDefaultTxSession(
        "Studio A", "192.168.1.100", "239.69.83.171", 5004, 8, 48000, "L24");
    session.sessionInfo = "8 channels from the live room";
    session.ttl = 16;
    session.ptimeUs = 125;
    session.framecount = 6;
    session.ptpMasterMAC = "00-1D-C1-FF-FE-12-34-56";
    session.ptpDomain = 127;

    const StreamInfo info = SDPParser::toStreamInfo(session);

    CHECK_FALSE(info.id.isNull());          // a fresh identifier per call
    CHECK(info.name == "Studio A");
    CHECK(info.description == "8 channels from the live room");
    CHECK(info.source.ip == "192.168.1.100");
    CHECK(info.source.port == 0);           // an SDP does not carry one
    CHECK(info.multicast.ip == "239.69.83.171");
    CHECK(info.multicast.port == 5004);
    CHECK(info.multicast.ttl == 16);
    CHECK(info.encoding == AudioEncoding::L24);
    CHECK(info.sampleRate == 48000);
    CHECK(info.numChannels == 8);
    CHECK(info.payloadType == session.payloadType);
    CHECK(info.ptime == 125);
    CHECK(info.framecount == 6);
    CHECK(info.ptp.domain == 127);
    CHECK(info.ptp.masterMAC == "00-1D-C1-FF-FE-12-34-56");
    CHECK(info.ptp.enabled);
}

TEST_CASE("Two sessions converted in turn get identifiers of their own") {
    const SDPSession session = SDPParser::createDefaultTxSession(
        "Studio A", "192.168.1.100", "239.69.0.1", 5004, 2, 48000);
    CHECK(SDPParser::toStreamInfo(session).id != SDPParser::toStreamInfo(session).id);
}

TEST_CASE("An encoding the engine has no format for becomes Unknown") {
    SDPSession session = SDPParser::createDefaultTxSession(
        "Studio A", "192.168.1.100", "239.69.0.1", 5004, 2, 48000, "L16");
    CHECK(SDPParser::toStreamInfo(session).encoding == AudioEncoding::L16);

    session.encoding = "AM824";
    CHECK(SDPParser::toStreamInfo(session).encoding == AudioEncoding::Unknown);
}

TEST_CASE("A negative PTP domain converts to PTP being switched off") {
    SDPSession session = SDPParser::createDefaultTxSession(
        "Studio A", "192.168.1.100", "239.69.0.1", 5004, 2, 48000);
    session.ptpDomain = -1;
    CHECK_FALSE(SDPParser::toStreamInfo(session).ptp.enabled);
}

TEST_CASE("A stream description becomes a session again") {
    StreamInfo info;
    info.id = StreamID::generate();
    info.name = "Studio B";
    info.description = "the other room";
    info.source.ip = "192.168.1.101";
    info.multicast = NetworkAddress{"239.69.83.172", 5006};
    info.multicast.ttl = 8;
    info.encoding = AudioEncoding::L16;
    info.sampleRate = 44100;
    info.numChannels = 2;
    info.payloadType = 98;
    info.ptime = 250;
    info.framecount = 11;
    info.ptp.domain = 42;
    info.ptp.masterMAC = "00-1D-C1-FF-FE-12-34-56";

    const SDPSession session = SDPParser::fromStreamInfo(info);

    CHECK(session.sessionName == "Studio B");
    CHECK(session.sessionInfo == "the other room");
    CHECK(session.sessionID != 0);
    CHECK(session.originAddress == "192.168.1.101");
    CHECK(session.sourceAddress == "192.168.1.101");
    CHECK(session.connectionAddress == "239.69.83.172");
    CHECK(session.port == 5006);
    CHECK(session.ttl == 8);
    CHECK(session.encoding == "L16");
    CHECK(session.sampleRate == 44100);
    CHECK(session.numChannels == 2);
    CHECK(session.payloadType == 98);
    CHECK(session.ptimeUs == 250);
    CHECK(session.framecount == 11);
    CHECK(session.ptpDomain == 42);
    CHECK(session.ptpMasterMAC == "00-1D-C1-FF-FE-12-34-56");
    CHECK(session.isValid());
}

TEST_CASE("An encoding with no SDP name of its own is written as L24") {
    StreamInfo info;
    info.name = "Studio B";
    info.multicast = NetworkAddress{"239.69.0.1", 5004};

    info.encoding = AudioEncoding::L24;
    CHECK(SDPParser::fromStreamInfo(info).encoding == "L24");

    info.encoding = AudioEncoding::L16;
    CHECK(SDPParser::fromStreamInfo(info).encoding == "L16");

    // DoP is carried as 24-bit PCM on the wire, and so is Unknown: the switch
    // has no other name to give them.
    info.encoding = AudioEncoding::DoP;
    CHECK(SDPParser::fromStreamInfo(info).encoding == "L24");
    info.encoding = AudioEncoding::Unknown;
    CHECK(SDPParser::fromStreamInfo(info).encoding == "L24");
}

TEST_CASE("A description of our own multicast stream is given a source") {
    SDPSession session;
    session.sessionName = "Studio A";
    session.originAddress = "192.168.1.100";
    session.connectionAddress = "239.69.83.171";

    SDPParser::nameOwnSource(session);
    CHECK(session.sourceAddress == "192.168.1.100");
}

TEST_CASE("nameOwnSource leaves alone every description that is not ours to name") {
    SDPSession session;
    session.sessionName = "Studio A";
    session.originAddress = "192.168.1.100";
    session.connectionAddress = "239.69.83.171";

    SUBCASE("one that already names a source") {
        session.sourceAddress = "10.0.0.5";
        SDPParser::nameOwnSource(session);
        CHECK(session.sourceAddress == "10.0.0.5");
    }
    SUBCASE("one with no origin address to offer") {
        session.originAddress.clear();
        SDPParser::nameOwnSource(session);
        CHECK(session.sourceAddress.empty());
    }
    SUBCASE("a unicast destination, which needs no source filter") {
        session.connectionAddress = "192.168.1.50";
        SDPParser::nameOwnSource(session);
        CHECK(session.sourceAddress.empty());
    }
    SUBCASE("a destination above the multicast range") {
        session.connectionAddress = "240.0.0.1";
        SDPParser::nameOwnSource(session);
        CHECK(session.sourceAddress.empty());
    }
    SUBCASE("a destination with no dot in it at all") {
        session.connectionAddress = "localhost";
        SDPParser::nameOwnSource(session);
        CHECK(session.sourceAddress.empty());
    }
    SUBCASE("a destination whose first octet is not a number") {
        session.connectionAddress = "example.com";
        SDPParser::nameOwnSource(session);
        CHECK(session.sourceAddress.empty());
    }
    SUBCASE("a destination that begins with a dot") {
        session.connectionAddress = ".69.83.171";
        SDPParser::nameOwnSource(session);
        CHECK(session.sourceAddress.empty());
    }
    SUBCASE("an empty destination") {
        session.connectionAddress.clear();
        SDPParser::nameOwnSource(session);
        CHECK(session.sourceAddress.empty());
    }
}

TEST_CASE("Both ends of the multicast range are named, and nothing below it") {
    SDPSession session;
    session.originAddress = "192.168.1.100";

    session.connectionAddress = "224.0.0.1";
    session.sourceAddress.clear();
    SDPParser::nameOwnSource(session);
    CHECK(session.sourceAddress == "192.168.1.100");

    session.connectionAddress = "239.255.255.255";
    session.sourceAddress.clear();
    SDPParser::nameOwnSource(session);
    CHECK(session.sourceAddress == "192.168.1.100");

    session.connectionAddress = "223.255.255.255";
    session.sourceAddress.clear();
    SDPParser::nameOwnSource(session);
    CHECK(session.sourceAddress.empty());
}

TEST_CASE("Blank lines, comments and lines that are not records are skipped") {
    const std::string sdp =
        "v=0\r\n"
        "\r\n"
        "# a comment, which is not SDP but is written into fixtures\r\n"
        "s=Studio A\r\n"
        "x\r\n"                     // too short to be a record
        "not-a-record\r\n"          // no '=' in the second position
        "c=IN IP4 239.69.83.171/32\r\n"
        "m=audio 5004 RTP/AVP 96\r\n"
        "a=rtpmap:96 L24/48000/8\r\n";

    const auto parsed = SDPParser::parseString(sdp);
    REQUIRE(parsed.has_value());
    CHECK(parsed->sessionName == "Studio A");
    CHECK(parsed->numChannels == 8);
}

TEST_CASE("A version this parser does not speak is refused outright") {
    const std::string sdp =
        "v=1\r\n"
        "s=Studio A\r\n"
        "c=IN IP4 239.69.83.171/32\r\n"
        "m=audio 5004 RTP/AVP 96\r\n";

    CHECK_FALSE(SDPParser::parseString(sdp).has_value());
}

TEST_CASE("A malformed record fails the whole description") {
    const std::string head = "v=0\r\ns=Studio A\r\n";
    const std::string tail = "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/48000/8\r\n";

    SUBCASE("an origin line with too few fields") {
        CHECK_FALSE(SDPParser::parseString(head + "o=- 1 0 IN IP4\r\n" + tail).has_value());
    }
    SUBCASE("an origin line whose session id is not a number") {
        CHECK_FALSE(SDPParser::parseString(
            head + "o=- nope 0 IN IP4 192.168.1.100\r\n" + tail).has_value());
    }
    SUBCASE("a connection line with too few fields") {
        CHECK_FALSE(SDPParser::parseString(head + "c=IN IP4\r\n" + tail).has_value());
    }
    SUBCASE("a timing line with one field") {
        CHECK_FALSE(SDPParser::parseString(
            head + "c=IN IP4 239.69.83.171\r\nt=0\r\n" + tail).has_value());
    }
    SUBCASE("a timing line that is not numeric") {
        CHECK_FALSE(SDPParser::parseString(
            head + "c=IN IP4 239.69.83.171\r\nt=now later\r\n" + tail).has_value());
    }
    SUBCASE("a media line with too few fields") {
        CHECK_FALSE(SDPParser::parseString(
            head + "c=IN IP4 239.69.83.171\r\nm=audio 5004 RTP/AVP\r\n").has_value());
    }
    SUBCASE("a media line whose port is not a number") {
        CHECK_FALSE(SDPParser::parseString(
            head + "c=IN IP4 239.69.83.171\r\nm=audio http RTP/AVP 96\r\n").has_value());
    }
    SUBCASE("a media line whose payload type is not a number") {
        CHECK_FALSE(SDPParser::parseString(
            head + "c=IN IP4 239.69.83.171\r\nm=audio 5004 RTP/AVP audio\r\n").has_value());
    }
    SUBCASE("an rtpmap with no format at all") {
        CHECK_FALSE(SDPParser::parseString(
            head + "c=IN IP4 239.69.83.171\r\n" + "a=rtpmap:96\r\n").has_value());
    }
    SUBCASE("an rtpmap whose clock rate is missing") {
        CHECK_FALSE(SDPParser::parseString(
            head + "c=IN IP4 239.69.83.171\r\n" + "a=rtpmap:96 L24\r\n").has_value());
    }
    SUBCASE("an rtpmap whose clock rate is not a number") {
        CHECK_FALSE(SDPParser::parseString(
            head + "c=IN IP4 239.69.83.171\r\n" + "a=rtpmap:96 L24/fast/8\r\n").has_value());
    }
}

TEST_CASE("An rtpmap for a format the m= line did not select is ignored") {
    // A multi-format offer is legal, and every a=rtpmap line used to be taken:
    // the payload type on the line was split out and dropped, so the LAST line
    // won whatever the m= line had selected. The session below is PT 96, 24-bit
    // stereo; taking the PT 97 line left it claiming L16 and 8 channels, and a
    // receiver decoding the real PT 96 traffic at the wrong width and stride
    // produces noise with nothing reported.
    const auto session = SDPParser::parseString(
        "v=0\r\n"
        "o=- 1 0 IN IP4 192.168.1.100\r\n"
        "s=Studio A\r\n"
        "c=IN IP4 239.69.83.171\r\n"
        "t=0 0\r\n"
        "m=audio 5004 RTP/AVP 96\r\n"
        "a=rtpmap:96 L24/48000/2\r\n"
        "a=rtpmap:97 L16/48000/8\r\n");
    REQUIRE(session.has_value());
    CHECK(session->payloadType == 96);
    CHECK(session->encoding == "L24");
    CHECK(session->numChannels == 2);
}

TEST_CASE("A media line whose numbers do not fit their fields is refused") {
    // Both narrow -- port into uint16_t, payloadType into uint8_t -- and an
    // unchecked assignment reduced them modulo the width instead: port 70000
    // became 4464 and the driver bound a port nobody had asked for.
    const std::string head = "v=0\r\ns=Studio A\r\nc=IN IP4 239.69.83.171\r\n";
    const std::string rtpmap = "a=rtpmap:96 L24/48000/2\r\n";
    CHECK_FALSE(SDPParser::parseString(
        head + "m=audio 70000 RTP/AVP 96\r\n" + rtpmap).has_value());
    CHECK_FALSE(SDPParser::parseString(
        head + "m=audio 65536 RTP/AVP 96\r\n" + rtpmap).has_value());
    CHECK_FALSE(SDPParser::parseString(
        head + "m=audio 5004 RTP/AVP 353\r\n" + rtpmap).has_value());
    // A zero channel count is not a stream anything here can carry, and it
    // reached the Manager app as a UInt16 underflow while rendering it.
    CHECK_FALSE(SDPParser::parseString(
        head + "m=audio 5004 RTP/AVP 96\r\n" + "a=rtpmap:96 L24/48000/0\r\n").has_value());
}

TEST_CASE("A description that parses but describes nothing usable is refused") {
    // Every record is well formed; what is missing is the session name, which
    // validation requires.
    const std::string sdp =
        "v=0\r\n"
        "c=IN IP4 239.69.83.171/32\r\n"
        "m=audio 5004 RTP/AVP 96\r\n"
        "a=rtpmap:96 L24/48000/8\r\n";

    CHECK_FALSE(SDPParser::parseString(sdp).has_value());
}

TEST_CASE("A connection address without a TTL keeps the default one") {
    const std::string sdp =
        "v=0\r\n"
        "s=Studio A\r\n"
        "c=IN IP4 239.69.83.171\r\n"
        "m=audio 5004 RTP/AVP 96\r\n"
        "a=rtpmap:96 L24/48000/8\r\n";

    const auto parsed = SDPParser::parseString(sdp);
    REQUIRE(parsed.has_value());
    CHECK(parsed->connectionAddress == "239.69.83.171");
    CHECK(parsed->ttl == 32);
}

TEST_CASE("A TTL that is not a number is refused") {
    // RFC 4566 sec 5.7 and its grammar: what follows the slash is a number.
    for (const std::string suffix : {"none", "abc", ""}) {
        CAPTURE(suffix);
        CHECK_FALSE(SDPParser::parseString(
            "v=0\r\n"
            "s=Studio A\r\n"
            "c=IN IP4 239.69.83.171/" + suffix + "\r\n"
            "m=audio 5004 RTP/AVP 96\r\n"
            "a=rtpmap:96 L24/48000/8\r\n").has_value());
    }
}

// ===========================================================================
// What RFC 4566 and RFC 3551 settle.
// ===========================================================================

namespace {

const std::string kSessionHead =
    "v=0\r\n"
    "o=- 1 1 IN IP4 192.168.1.50\r\n"
    "s=Studio A\r\n"
    "c=IN IP4 239.69.0.1/32\r\n"
    "t=0 0\r\n";

const std::string kAudio =
    "m=audio 5004 RTP/AVP 96\r\n"
    "a=rtpmap:96 L24/48000/8\r\n";

/// A description whose connection line is `connection`, all else being good.
std::optional<SDPSession> withConnection(const std::string& connection) {
    return SDPParser::parseString("v=0\r\ns=Studio A\r\n" + connection + "\r\n" + kAudio);
}

} // namespace

TEST_CASE("An rtpmap that states no channel count means one channel") {
    // RFC 4566 sec 6: the encoding parameter is the number of channels, and it
    // "may be omitted if the number of channels is one".
    const auto mono = SDPParser::parseString(
        kSessionHead + "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/48000\r\n");
    REQUIRE(mono.has_value());
    CHECK(mono->numChannels == 1);

    const auto stereo = SDPParser::parseString(
        kSessionHead + "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/48000/2\r\n");
    REQUIRE(stereo.has_value());
    CHECK(stereo->numChannels == 2);
}

TEST_CASE("The first audio media is the stream, whatever else is described") {
    // Every line of the video belongs to the video, including ones this
    // parser would refuse if they were the audio's.
    const std::string video =
        "m=video 6000 RTP/AVP 112\r\n"
        "i=Camera\r\n"
        "c=IN IP4 239.99.99.99/300\r\n"
        "a=rtpmap:112 raw/90000\r\n"
        "a=sendonly\r\n"
        "a=ptime:9\r\n"
        "a=ts-refclk:ptp=IEEE1588-2008:AA-AA-AA-FF-FE-AA-AA-AA:9\r\n"
        "a=mediaclk:sender\r\n"
        "a=mid:V\r\n";
    const std::string application = "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n";
    const std::string secondAudio =
        "m=audio 5010 RTP/AVP 97\r\n"
        "c=IN IP4 239.69.0.9/16\r\n"
        "a=rtpmap:97 L16/96000/2\r\n";

    std::string sdp;
    SUBCASE("alone") { sdp = kSessionHead + kAudio; }
    SUBCASE("video after it") { sdp = kSessionHead + kAudio + video; }
    SUBCASE("video before it") { sdp = kSessionHead + video + kAudio; }
    SUBCASE("a media whose format is not a number, before it") {
        sdp = kSessionHead + application + kAudio;
    }
    SUBCASE("a second audio after it") { sdp = kSessionHead + kAudio + secondAudio; }
    SUBCASE("everything at once") {
        sdp = kSessionHead + application + video + kAudio + video + secondAudio;
    }

    const auto session = SDPParser::parseString(sdp);
    REQUIRE(session.has_value());
    CHECK(session->mediaType == "audio");
    CHECK(session->port == 5004);
    CHECK(session->payloadType == 96);
    CHECK(session->encoding == "L24");
    CHECK(session->sampleRate == 48000);
    CHECK(session->numChannels == 8);
    CHECK(session->connectionAddress == "239.69.0.1");
    CHECK(session->ttl == 32);
    CHECK(session->sessionInfo.empty());
    CHECK(session->direction == "recvonly");
    CHECK(session->ptimeUs == 1000);
    CHECK(session->ptpMasterMAC.empty());
    CHECK(session->mediaClockType == "direct=0");
    CHECK(session->customAttributes.count("mid") == 0);
}

TEST_CASE("The connection address is the audio's own, then the session's") {
    const std::string noConnection = "v=0\r\ns=Studio A\r\nt=0 0\r\n";
    const std::string videoWithAddress =
        "m=video 6000 RTP/AVP 112\r\nc=IN IP4 239.99.99.99/32\r\n";

    // RFC 4566 sec 5.7: the media's line overrides the session's, TTL and all.
    const auto own = SDPParser::parseString(
        "v=0\r\ns=Studio A\r\nc=IN IP4 239.69.0.1/16\r\n"
        "m=audio 5004 RTP/AVP 96\r\nc=IN IP4 239.69.0.2\r\na=rtpmap:96 L24/48000/8\r\n");
    REQUIRE(own.has_value());
    CHECK(own->connectionAddress == "239.69.0.2");
    CHECK(own->ttl == 32);

    // Another media's address is not one to fall back on.
    CHECK_FALSE(SDPParser::parseString(noConnection + kAudio + videoWithAddress).has_value());
    CHECK_FALSE(SDPParser::parseString(noConnection + videoWithAddress + kAudio).has_value());
}

TEST_CASE("A description without an audio media describes no stream") {
    CHECK_FALSE(SDPParser::parseString(kSessionHead).has_value());
    CHECK_FALSE(SDPParser::parseString(
        kSessionHead + "m=video 6000 RTP/AVP 96\r\na=rtpmap:96 L24/48000/2\r\n").has_value());
}

TEST_CASE("Session-level attributes hold for the stream until its own say otherwise") {
    const std::string sessionLevel = kSessionHead +
        "a=ts-refclk:ptp=IEEE1588-2008:traceable\r\n"
        "a=mediaclk:direct=7\r\n"
        "a=source-filter: incl IN IP4 239.69.0.1 192.168.1.50\r\n"
        "a=inactive\r\n";

    const auto inherited = SDPParser::parseString(sessionLevel + kAudio);
    REQUIRE(inherited.has_value());
    CHECK(inherited->ptpTraceable);
    CHECK(inherited->mediaClockType == "direct=7");
    CHECK(inherited->sourceAddress == "192.168.1.50");
    CHECK(inherited->direction == "inactive");

    const auto overridden = SDPParser::parseString(
        sessionLevel + kAudio +
        "a=ts-refclk:ptp=IEEE1588-2008:00-11-22-FF-FE-33-44-55:5\r\n"
        "a=mediaclk:direct=9\r\n"
        "a=source-filter: incl IN IP4 239.69.0.1 192.168.1.51\r\n"
        "a=sendonly\r\n");
    REQUIRE(overridden.has_value());
    // Both forms cannot hold at once, and the traceable one is what
    // generate() writes when both are set.
    CHECK_FALSE(overridden->ptpTraceable);
    CHECK(overridden->ptpMasterMAC == "00-11-22-FF-FE-33-44-55");
    CHECK(overridden->ptpDomain == 5);
    CHECK(overridden->mediaClockType == "direct=9");
    CHECK(overridden->sourceAddress == "192.168.1.51");
    CHECK(overridden->direction == "sendonly");
}

TEST_CASE("A second description in the same text does not leak into the first") {
    const auto session = SDPParser::parseString(
        kSessionHead + kAudio +
        "v=0\r\no=- 2 1 IN IP4 192.168.1.99\r\ns=Other\r\nc=IN IP4 239.69.0.9/32\r\n"
        "t=0 0\r\nm=audio 5010 RTP/AVP 96\r\na=rtpmap:96 L16/48000/2\r\n");
    REQUIRE(session.has_value());
    CHECK(session->sessionName == "Studio A");
    CHECK(session->originAddress == "192.168.1.50");
    CHECK(session->connectionAddress == "239.69.0.1");
    CHECK(session->port == 5004);
}

TEST_CASE("A session with no meaningful name is one space, and is accepted") {
    // RFC 4566 sec 5.3: "If a session has no meaningful name, the value "s= "
    // SHOULD be used". An empty s= is the one it rules out.
    const std::string rest = "c=IN IP4 239.69.0.1/32\r\nt=0 0\r\n" + kAudio;

    const auto nameless = SDPParser::parseString("v=0\r\ns= \r\n" + rest);
    REQUIRE(nameless.has_value());
    CHECK(nameless->sessionName == " ");
    // And it survives being written and read again.
    SDPSession named = *nameless;
    named.originAddress = "192.168.1.50";
    const auto again = SDPParser::parseString(SDPParser::generate(named));
    REQUIRE(again.has_value());
    CHECK(again->sessionName == " ");

    CHECK_FALSE(SDPParser::parseString("v=0\r\ns=\r\n" + rest).has_value());

    // A name that is there is still trimmed.
    const auto padded = SDPParser::parseString("v=0\r\ns= Studio A \r\n" + rest);
    REQUIRE(padded.has_value());
    CHECK(padded->sessionName == "Studio A");
}

TEST_CASE("A connection line yields the address it carries or nothing") {
    SUBCASE("two spaces between fields do not move the address") {
        for (const std::string line : {"c=IN  IP4 239.1.1.1/32", "c=IN IP4  239.1.1.1/32",
                                       "c=  IN   IP4   239.1.1.1/32  "}) {
            CAPTURE(line);
            const auto session = withConnection(line);
            REQUIRE(session.has_value());
            CHECK(session->connectionType == "IN");
            CHECK(session->connectionNetwork == "IP4");
            CHECK(session->connectionAddress == "239.1.1.1");
        }
    }
    SUBCASE("addresses and host names") {
        for (const std::string address : {"192.168.1.7", "0.0.0.0", "studio.example.com",
                                          "localhost"}) {
            CAPTURE(address);
            const auto session = withConnection("c=IN IP4 " + address);
            REQUIRE(session.has_value());
            CHECK(session->connectionAddress == address);
        }
        for (const std::string address : {"FF15::101", "::1", "::", "2001:db8:0:0:0:0:0:1",
                                          "::ffff:192.0.2.1", "studio.example.com"}) {
            CAPTURE(address);
            const auto session = withConnection("c=IN IP6 " + address);
            REQUIRE(session.has_value());
            CHECK(session->connectionAddress == address);
        }
    }
    SUBCASE("what is not one") {
        for (const std::string line : {
                 "c=IN IP4 IP4", "c=IN IP4 256.1.1.1", "c=IN IP4 239.1.1", "c=IN IP4 239.1.1.1.1",
                 "c=IN IP4 239.1.1.", "c=IN IP4 239.01.1.1", "c=IN IP4 /32", "c=IN IP4 -bad.example",
                 "c=IN IP4 bad..example", "c=IN IP4 a!b.example", "c=IN IP4 FF15::101",
                 "c=IN IP6 239.1.1.1", "c=IN IP6 1::2::3", "c=IN IP6 1:2:3", "c=IN IP6 12345::1",
                 "c=IN IP6 1:2:3:4:5:6:7:8:9", "c=IN IP6 :1", "c=IN IP6 1:",
                 "c=IN IP5 239.1.1.1", "c=XX IP4 239.1.1.1", "c=IN IP4 239.1.1.1 /32"}) {
            CAPTURE(line);
            CHECK_FALSE(withConnection(line).has_value());
        }
    }
}

TEST_CASE("The number after an IPv6 address counts addresses, it is not a TTL") {
    // RFC 4566 sec 5.7: "IPv6 multicast does not use TTL scoping".
    const auto session = withConnection("c=IN IP6 FF15::101/3");
    REQUIRE(session.has_value());
    CHECK(session->connectionAddress == "FF15::101");
    CHECK(session->ttl == 32);
    CHECK(SDPParser::generate(*session).find("c=IN IP6 FF15::101\r\n") != std::string::npos);
}

TEST_CASE("An origin line is read by its fields, not by its spaces") {
    const std::string rest = "s=Studio A\r\nc=IN IP4 239.69.0.1/32\r\nt=0 0\r\n" + kAudio;

    const auto spaced = SDPParser::parseString(
        "v=0\r\no=-  7 8  IN IP4  192.168.1.50\r\n" + rest);
    REQUIRE(spaced.has_value());
    CHECK(spaced->originUsername == "-");
    CHECK(spaced->sessionID == 7);
    CHECK(spaced->sessionVersion == 8);
    CHECK(spaced->originNetworkType == "IN");
    CHECK(spaced->originAddressType == "IP4");
    CHECK(spaced->originAddress == "192.168.1.50");

    CHECK_FALSE(SDPParser::parseString(
        "v=0\r\no=- 7 8 IN IP4 IP4\r\n" + rest).has_value());
    CHECK_FALSE(SDPParser::parseString(
        "v=0\r\no=- 7 8 IN IP4 192.168.1.500\r\n" + rest).has_value());
    CHECK_FALSE(SDPParser::parseString(
        "v=0\r\no=- 7 8 IP4 IN 192.168.1.50\r\n" + rest).has_value());
}

TEST_CASE("The session id and version are whole decimal numbers") {
    // RFC 4566 sec 5.2 and sec 9: both are numeric strings, digits only.
    const auto origin = [](const std::string& numbers) {
        return SDPParser::parseString("v=0\r\no=- " + numbers + " IN IP4 192.168.1.50\r\n" +
                                      "s=Studio A\r\nc=IN IP4 239.69.0.1/32\r\nt=0 0\r\n" + kAudio);
    };
    const auto largest = origin("18446744073709551615 18446744073709551615");
    REQUIRE(largest.has_value());
    CHECK(largest->sessionID == UINT64_MAX);
    CHECK(largest->sessionVersion == UINT64_MAX);

    for (const std::string bad : {"-1 1", "1 -1", "12abc 1", "1 12abc", "+1 1", "abc 1",
                                  "18446744073709551616 1"}) {
        CAPTURE(bad);
        CHECK_FALSE(origin(bad).has_value());
    }
}

TEST_CASE("A timing line is read by its fields, and they are whole numbers") {
    const auto timing = [](const std::string& value) {
        return SDPParser::parseString("v=0\r\ns=Studio A\r\nc=IN IP4 239.69.0.1/32\r\nt=" +
                                      value + "\r\n" + kAudio);
    };
    REQUIRE(timing("0  0").has_value());
    const auto bounded = timing("3034423619   3042462419");
    REQUIRE(bounded.has_value());
    CHECK(bounded->timeStart == 3034423619u);
    CHECK(bounded->timeStop == 3042462419u);

    for (const std::string bad : {"0", "-1 0", "0 -1", "0 12abc"}) {
        CAPTURE(bad);
        CHECK_FALSE(timing(bad).has_value());
    }
}

TEST_CASE("Only an IPv4 multicast literal gets a source filter of its own") {
    const auto sourceFor = [](const std::string& destination) {
        SDPSession session;
        session.originAddress = "192.168.1.50";
        session.connectionAddress = destination;
        SDPParser::nameOwnSource(session);
        return session.sourceAddress;
    };
    CHECK(sourceFor("239.69.0.1") == "192.168.1.50");
    CHECK(sourceFor("192.168.1.7").empty());
    // Host names that start like an address, one with a number no int holds.
    CHECK(sourceFor("239.example.com").empty());
    CHECK(sourceFor("99999999999.example.com").empty());
}

TEST_CASE("A dynamic payload type says nothing without its rtpmap") {
    // RFC 3551 sec 3 and 6: 96-127 are bound to an encoding by the description
    // and by nothing else.
    const auto media = [](const std::string& lines) {
        return SDPParser::parseString(kSessionHead + lines);
    };
    CHECK_FALSE(media("m=audio 5004 RTP/AVP 96\r\n").has_value());
    CHECK_FALSE(media("m=audio 5004 RTP/AVP 97\r\n").has_value());
    CHECK_FALSE(media("m=audio 5004 RTP/AVP 127\r\n").has_value());
    // Somebody else's rtpmap is not this one's.
    CHECK_FALSE(media("m=audio 5004 RTP/AVP 96\r\na=rtpmap:97 L24/48000/2\r\n").has_value());
    // Nor is one that came before any media.
    CHECK_FALSE(media("a=rtpmap:97 L24/48000/2\r\nm=audio 5004 RTP/AVP 97\r\n").has_value());
    // A static type of another encoding is not L24 either: 0 is PCMU.
    CHECK_FALSE(media("m=audio 5004 RTP/AVP 0\r\n").has_value());
}

TEST_CASE("The two static linear types need no rtpmap") {
    // RFC 3551 table 4: 10 is L16/44100/2 and 11 is L16/44100/1.
    const auto stereo = SDPParser::parseString(kSessionHead + "m=audio 5004 RTP/AVP 10\r\n");
    REQUIRE(stereo.has_value());
    CHECK(stereo->payloadType == 10);
    CHECK(stereo->encoding == "L16");
    CHECK(stereo->sampleRate == 44100);
    CHECK(stereo->numChannels == 2);

    const auto mono = SDPParser::parseString(kSessionHead + "m=audio 5004 RTP/AVP 11\r\n");
    REQUIRE(mono.has_value());
    CHECK(mono->encoding == "L16");
    CHECK(mono->sampleRate == 44100);
    CHECK(mono->numChannels == 1);
}

TEST_CASE("A number that does not fit its field is refused, never wrapped") {
    const auto ttl = [](const std::string& suffix) {
        return withConnection("c=IN IP4 239.1.1.1/" + suffix);
    };
    REQUIRE(ttl("255").has_value());
    CHECK(ttl("255")->ttl == 255);
    REQUIRE(ttl("16/4").has_value());
    CHECK(ttl("16/4")->ttl == 16);
    for (const std::string bad : {"256", "288", "-1", "99999999999999999999", "16x", "16/x"}) {
        CAPTURE(bad);
        CHECK_FALSE(ttl(bad).has_value());
    }

    const auto media = [](const std::string& port, const std::string& type,
                          const std::string& format) {
        return SDPParser::parseString(kSessionHead + "m=audio " + port + " RTP/AVP " + type +
                                      "\r\na=rtpmap:96 " + format + "\r\n");
    };
    REQUIRE(media("5004", "96", "L24/48000/2").has_value());
    // RFC 4566 sec 5.14: <port>/<number of ports>.
    REQUIRE(media("5004/2", "96", "L24/48000/2").has_value());
    CHECK(media("5004/2", "96", "L24/48000/2")->port == 5004);

    for (const std::string port : {"65536", "70000", "-1", "+5004", "5004x", "0x138C",
                                   "4294972300", "5004/x"}) {
        CAPTURE(port);
        CHECK_FALSE(media(port, "96", "L24/48000/2").has_value());
    }
    for (const std::string type : {"128", "352", "96x", "+96", "4294967392"}) {
        CAPTURE(type);
        CHECK_FALSE(media("5004", type, "L24/48000/2").has_value());
    }
    // 4295015296 is 2^32 + 48000.
    for (const std::string format : {"L24/4295015296/2", "L24/-48000/2", "L24/48000x/2",
                                     "L24/48000/0", "L24/48000/65538", "L24/48000/-2",
                                     "L24/48000/2x", "L24/48000/99999999999999999999"}) {
        CAPTURE(format);
        CHECK_FALSE(media("5004", "96", format).has_value());
    }
    // The payload type an rtpmap names is a number too: 352 is not 96.
    CHECK_FALSE(SDPParser::parseString(
        kSessionHead + kAudio + "a=rtpmap:352 L16/48000/2\r\n").has_value());
    // 2^32, which 32 bits would hold as 0: "no framecount".
    CHECK_FALSE(SDPParser::parseString(
        kSessionHead + kAudio + "a=framecount:4294967296\r\n").has_value());
}

TEST_CASE("Encoding names are compared without regard to case") {
    // RFC 4855 sec 3. What comes out is the one spelling the rest of the
    // program compares against.
    for (const auto& [written, canonical] :
         std::vector<std::pair<std::string, std::string>>{
             {"l24", "L24"}, {"l16", "L16"}, {"am824", "AM824"}, {"L24", "L24"}}) {
        CAPTURE(written);
        const auto session = SDPParser::parseString(
            kSessionHead + "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 " + written + "/48000/2\r\n");
        REQUIRE(session.has_value());
        CHECK(session->encoding == canonical);
    }
}

} // namespace Tests
} // namespace AES67
