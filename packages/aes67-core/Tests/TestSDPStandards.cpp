//
// TestSDPStandards.cpp
//
// What the standards settle about a session description: RFC 4566 for the
// lines themselves, RFC 3551 for the payload types, RFC 4855 for the encoding
// names and RFC 7273 for the reference clock. What the parser does with the
// descriptions real equipment writes is in TestSDPParser and TestInteropSDP.
//

#include "Driver/RefusalLog.h"
#include "Driver/SDPParser.h"
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <cstdint>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace AES67 {
namespace Tests {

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

TEST_CASE("A PTP domain is a whole number that fits, or stays what it was") {
    // IEEE 1588 gives the domain one octet. The clock is information about the
    // stream and not the stream, so a bad one never refuses the description.
    const auto clock = [](const std::string& suffix) {
        return SDPParser::parseString(
            kSessionHead + kAudio + "a=ts-refclk:ptp=IEEE1588-2008:00-11-22-FF-FE-33-44-55" +
            suffix + "\r\n");
    };
    for (const std::string good : {":5", ":domain-nmbr=5"}) {
        CAPTURE(good);
        REQUIRE(clock(good).has_value());
        CHECK(clock(good)->ptpDomain == 5);
    }
    REQUIRE(clock(":255").has_value());
    CHECK(clock(":255")->ptpDomain == 255);

    for (const std::string bad : {":256", ":4294967301", ":12abc", ":-1", ":domain-nmbr=256",
                                  ":domain-nmbr=12abc", ":domain-nmbr=-1", ":domain-nmbr="}) {
        CAPTURE(bad);
        const auto session = clock(bad);
        REQUIRE(session.has_value());
        CHECK(session->ptpDomain == SDPSession{}.ptpDomain);
        // A second clock line that says no domain leaves the first one's.
        const auto kept = SDPParser::parseString(
            kSessionHead + kAudio +
            "a=ts-refclk:ptp=IEEE1588-2008:00-11-22-FF-FE-33-44-55:5\r\n"
            "a=ts-refclk:ptp=IEEE1588-2008:00-11-22-FF-FE-33-44-55" + bad + "\r\n");
        REQUIRE(kept.has_value());
        CHECK(kept->ptpDomain == 5);
    }
}

TEST_CASE("An rtpmap has two or three parts, none of them empty") {
    // RFC 4566 sec 6: <encoding name>/<clock rate>[/<encoding parameters>].
    const auto rtpmap = [](const std::string& format) {
        return SDPParser::parseString(
            kSessionHead + "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 " + format + "\r\n");
    };
    REQUIRE(rtpmap("L24/48000/2").has_value());
    for (const std::string bad : {"L24", "L24/", "L24/48000/", "L24//2", "/48000/2",
                                  "L24/48000/2/", "L24/48000/2/1"}) {
        CAPTURE(bad);
        CHECK_FALSE(rtpmap(bad).has_value());
    }
}

TEST_CASE("A v= or an o= after a media opens another description") {
    // RFC 4566 sec 5 puts both before any media, whether or not the first
    // description had one of its own.
    const std::string first = "s=Studio A\r\nc=IN IP4 239.69.0.1/32\r\nt=0 0\r\n" + kAudio;
    const std::string rest = "s=Other\r\nc=IN IP4 239.69.0.9/32\r\n";
    for (const std::string opening : {"v=0\r\n", "o=- 2 1 IN IP4 192.168.1.99\r\n"}) {
        CAPTURE(opening);
        const auto session = SDPParser::parseString(first + opening + rest);
        REQUIRE(session.has_value());
        CHECK(session->sessionName == "Studio A");
        CHECK(session->connectionAddress == "239.69.0.1");
        CHECK(session->originAddress.empty());
    }
}

TEST_CASE("The stream is the first audio media that can be opened") {
    // RFC 3264 sec 5.1: a media with port zero is not to be used. RFC 4566
    // sec 6: one that is a=inactive carries nothing. And one in an encoding
    // this does not carry is somebody else's alternative.
    const std::string usable = "m=audio 5010 RTP/AVP 97\r\na=rtpmap:97 L24/48000/2\r\n";
    std::string media;
    SUBCASE("the first has port zero") {
        media = "m=audio 0 RTP/AVP 96\r\na=rtpmap:96 L24/48000/8\r\n" + usable;
    }
    SUBCASE("the first is in another encoding") {
        media = "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 opus/48000/2\r\n" + usable;
    }
    SUBCASE("the first has a payload type nothing explains") {
        media = "m=audio 5004 RTP/AVP 0\r\n" + usable;
    }
    SUBCASE("the first has a clock rate of nothing") {
        media = "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/0/2\r\n" + usable;
    }
    SUBCASE("the first is one this cannot decode") {
        media = "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 AM824/48000/2\r\n" + usable;
    }
    SUBCASE("the first is on IPv6") {
        media = "m=audio 5004 RTP/AVP 96\r\nc=IN IP6 FF15::101\r\na=rtpmap:96 L24/48000/8\r\n" +
                usable;
    }
    SUBCASE("the first is inactive") { media = kAudio + "a=inactive\r\n" + usable; }
    SUBCASE("the session is inactive and the second media is not") {
        media = "a=inactive\r\n" + kAudio + usable + "a=recvonly\r\n";
    }
    SUBCASE("two in a row are not it") {
        media = kAudio + "a=inactive\r\n" + "m=audio 0 RTP/AVP 96\r\n" + usable + kAudio;
    }
    const auto session = SDPParser::parseString(kSessionHead + media);
    REQUIRE(session.has_value());
    CHECK(session->port == 5010);
    CHECK(session->payloadType == 97);
    CHECK(session->numChannels == 2);
    CHECK(session->direction == "recvonly");
}

TEST_CASE("With no audio media that can be opened, the first one is described") {
    const std::string second = "m=audio 5010 RTP/AVP 97\r\na=rtpmap:97 L24/48000/2\r\n";
    // Inactive now is still the session's stream: it may start later.
    const auto inactive = SDPParser::parseString(
        kSessionHead + kAudio + "a=inactive\r\n" + second + "a=inactive\r\n");
    REQUIRE(inactive.has_value());
    CHECK(inactive->port == 5004);
    CHECK(inactive->direction == "inactive");

    CHECK_FALSE(SDPParser::parseString(
        kSessionHead + "m=audio 0 RTP/AVP 96\r\na=rtpmap:96 L24/48000/8\r\n").has_value());
    // A malformed media is a malformed description, not one to step over.
    CHECK_FALSE(SDPParser::parseString(
        kSessionHead + "m=audio 70000 RTP/AVP 96\r\na=rtpmap:96 L24/48000/8\r\n" +
        second).has_value());
    CHECK_FALSE(SDPParser::parseString(
        kSessionHead + "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/48000x/8\r\n" +
        second).has_value());
}

TEST_CASE("A stream only another receiver could open is still described") {
    // Preferring L16 and L24 on IPv4 is a choice between streams, not a rule
    // about what a description may say.
    for (const std::string media :
         {"m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 AM824/48000/2\r\n",
          "m=audio 5004 RTP/AVP 96\r\nc=IN IP6 FF15::101\r\na=rtpmap:96 L24/48000/2\r\n"}) {
        CAPTURE(media);
        const auto session = SDPParser::parseString(
            kSessionHead + kAudio + "a=inactive\r\n" + media + "m=audio 0 RTP/AVP 10\r\n");
        REQUIRE(session.has_value());
        CHECK(session->port == 5004);
        CHECK(session->numChannels == 2);
        CHECK(session->direction == "recvonly");
    }
}

TEST_CASE("The lines a listing reads are those of the stream that is opened") {
    const std::string sdp =
        kSessionHead + "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/0/2\r\n" +
        "m=audio 5010 RTP/AVP 97\r\na=rtpmap:97 L24/48000/2\r\n";
    const SDPSession readable = SDPParser::parseReadable(sdp);
    CHECK(readable.port == 5010);
    const auto opened = SDPParser::parseString(sdp);
    REQUIRE(opened.has_value());
    CHECK(readable.port == opened->port);
    CHECK(readable.connectionAddress == opened->connectionAddress);
    CHECK(readable.sessionName == opened->sessionName);
}

TEST_CASE("What can be read of a refused description is read by the parser's rules") {
    const std::string clock = "a=ts-refclk:ptp=IEEE1588-2008:00-1D-C1-FF-FE-12-34-56";
    // No rtpmap for a dynamic payload type: parseString() refuses it.
    const std::string audio = "m=audio 5006 RTP/AVP 97\r\n";
    const std::string named = "v=0\r\ns=Odd\r\n";
    const std::string at = "c=IN IP4 239.1.1.1/32\r\n";
    const auto read = [](const std::string& sdp) {
        CHECK_FALSE(SDPParser::parseString(sdp).has_value());
        return SDPParser::parseReadable(sdp);
    };

    const SDPSession whole = read(named + at + audio + clock + ":5\r\n");
    CHECK(whole.sessionName == "Odd");
    CHECK(whole.connectionAddress == "239.1.1.1");
    CHECK(whole.port == 5006);
    CHECK(whole.ptpDomain == 5);

    // The source that a filter names is part of what the lines say.
    CHECK(read(named + at + audio + "a=source-filter: incl IN IP4 239.1.1.1 192.168.1.50\r\n")
              .sourceAddress == "192.168.1.50");

    // The media's clock replaces the session's whole (RFC 7273 sec 4), its
    // domain too when the media's states none.
    CHECK(read(named + at + clock + ":9\r\n" + audio + clock + "\r\n").ptpDomain == 0);
    CHECK(read(named + at + clock + ":9\r\n" + audio).ptpDomain == 9);
    // Only an a= line is an attribute.
    CHECK(read(named + "i=ts-refclk:ptp=IEEE1588-2008:x:44\r\n" + at + audio).ptpDomain == 0);

    // A malformed line gives nothing, not what an earlier one gave, and the
    // lines after it are still read.
    const SDPSession lost = read(named + at + audio + "c=IN IP4 IP4\r\n" + clock + ":5\r\n");
    CHECK(lost.connectionAddress.empty());
    CHECK(lost.port == 5006);
    CHECK(lost.ptpDomain == 5);
    CHECK(read(named + at + "m=audio 70000 RTP/AVP 97\r\n").port == 0);
    CHECK(read(named + at + "m=audio\r\n").port == 0);
    CHECK(read(named + at + "m=audio 5006\r\n").port == 5006);

    // No audio is described, so there is no port, not the default one.
    const SDPSession silent = read(named + at + "m=video 5006 RTP/AVP 97\r\n");
    CHECK(silent.sessionName == "Odd");
    CHECK(silent.port == 0);
}

TEST_CASE("A clock domain is read where no reference clock states one") {
    const auto domainOf = [](const std::string& lines) {
        const auto read = SDPParser::parseString(kSessionHead + kAudio + lines);
        REQUIRE(read.has_value());
        return read->ptpDomain;
    };
    CHECK(domainOf("a=clock-domain:PTPv2 5\r\n") == 5);
    CHECK(domainOf("a=ts-refclk:ptp=IEEE1588-2019:AA-AA-AA-FF-FE-AA-AA-AA:7\r\n") == 7);
    CHECK(domainOf("a=ts-refclk:ptp=IEEE1588-2008:AA-AA-AA-FF-FE-AA-AA-AA:3\r\n"
                   "a=clock-domain:PTPv2 5\r\n") == 3);
    CHECK(domainOf("a=ts-refclk:ptp=IEEE1588-2008:traceable\r\n"
                   "a=clock-domain:PTPv2 5\r\n") == 5);
    // Not a domain: no number, too large a one, or another protocol's.
    CHECK(domainOf("a=clock-domain:PTPv2\r\n") == 0);
    CHECK(domainOf("a=clock-domain:PTPv2 256\r\n") == 0);
    CHECK(domainOf("a=clock-domain:local 5\r\n") == 0);
}

TEST_CASE("The domain of each case the Manager reads too") {
    std::ifstream file(AES67_FIXTURE_DIR "/sdp-clock-domain.txt");
    std::string line;
    int cases = 0;
    while (std::getline(file, line)) {
        if (line.empty() || line.front() == '#') continue;
        std::istringstream fields(line);
        std::string expected;
        std::string attribute;
        std::string sdp = kSessionHead + kAudio;
        std::getline(fields, expected, '|');
        while (std::getline(fields, attribute, '|')) sdp += attribute + "\r\n";
        CAPTURE(line);
        const auto read = SDPParser::parseString(sdp);
        REQUIRE(read.has_value());
        CHECK(read->ptpDomain == std::stoi(expected));
        ++cases;
    }
    CHECK(cases > 0);
}

TEST_CASE("The source filter of an IPv6 session says IP6") {
    SDPSession session = SDPParser::createDefaultTxSession(
        "Six", "fd00::1", "ff05::1", 5004, 2, 48000, "L24");
    session.connectionNetwork = "IP6";
    session.originAddressType = "IP6";
    CHECK(SDPParser::generate(session).find("a=source-filter: incl IN IP6 ff05::1 fd00::1") !=
          std::string::npos);
    session.hearOnly("fd00::2");
    REQUIRE(session.sourceFilters.size() == 1);
    CHECK(session.sourceFilters.front().addressTypes == "IP6");
}

TEST_CASE("A dash is no more of a session name than a space") {
    // RFC 8866 sec 5.3 recommends "s= " or "s=-" for a session with no
    // meaningful name.
    const auto dash = SDPParser::parseString(
        "v=0\r\ns=-\r\nc=IN IP4 239.69.0.1/32\r\nt=0 0\r\n" + kAudio);
    REQUIRE(dash.has_value());
    CHECK(dash->sessionName == "-");
    CHECK_FALSE(dash->isNamed());
    CHECK(SDPFields::sessionLabel("-", "239.69.0.1", 5004) == "239.69.0.1:5004");
    CHECK(SDPFields::sessionLabel("A-B", "239.69.0.1", 5004) == "A-B");
}

TEST_CASE("A refusal says which line it was and what it should have been") {
    const auto why = [](const std::string& sdp) {
        std::string refusal;
        CHECK_FALSE(SDPParser::parseString(sdp, &refusal).has_value());
        return refusal;
    };
    const std::string rest = "c=IN IP4 239.69.0.1/32\r\nt=0 0\r\n" + kAudio;
    CHECK(why("v=0\r\no=- 1 1 IN IP4\r\ns=A\r\n" + rest) ==
          "line \"o=- 1 1 IN IP4\": expected "
          "<username> <sess-id> <sess-version> IN IP4|IP6 <address>");
    CHECK(why(kSessionHead + kAudio + "a=rtpmap:96 L24/48000/\r\n").rfind(
              "line \"a=rtpmap:96 L24/48000/\": ", 0) == 0);
    CHECK(why(kSessionHead) == "no audio media (m=audio)");
    CHECK(why(kSessionHead + "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 opus/48000/2\r\n") ==
          "Invalid encoding: opus");

    // It came from the network: no control characters, and not all of a long one.
    const std::string hostile = why("v=0\r\ns=A\r\nc=\x1B[2J\r\n");
    CHECK(hostile.find('\x1B') == std::string::npos);
    CHECK(hostile.rfind("line \"c=?[2J\"", 0) == 0);
    CHECK(why("v=0\r\ns=A\r\nc=" + std::string(5000, 'x') + "\r\n").size() < 300);

    // Cut between characters: this goes out in JSON, which has to be UTF-8.
    std::string accented;
    while (accented.size() < 500) accented += "\xC3\xA9";
    for (const std::string pad : {"", "x"}) {
        const std::string cut = why("v=0\r\ns=A\r\nc=" + pad + accented + "\r\n");
        const size_t dots = cut.find("...");
        REQUIRE(dots != std::string::npos);
        CHECK(cut[dots - 1] == '\xA9');
    }

    // Nothing to say about one that is accepted.
    std::string untouched = "before";
    CHECK(SDPParser::parseString(kSessionHead + kAudio, &untouched).has_value());
    CHECK(untouched == "before");
}

TEST_CASE("A refused description is logged once, and only so many are") {
    RefusalLog log;
    CHECK(log.next("first") == RefusalLog::Answer::Log);
    CHECK(log.next("first") == RefusalLog::Answer::Skip);
    for (size_t i = 2; i < RefusalLog::kMaxDescriptions; ++i) {
        CHECK(log.next(std::to_string(i)) == RefusalLog::Answer::Log);
    }
    CHECK(log.next("last") == RefusalLog::Answer::LogAndSayItIsTheLast);
    CHECK(log.next("one more") == RefusalLog::Answer::Skip);
}

} // namespace Tests
} // namespace AES67
