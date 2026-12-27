//
// TestSAPListener.cpp
// AES67 macOS Driver
//
// SAP announcement parsing (RFC 2974), which until now had no test of its
// own — the audit of 2026-09-04 counted it among the components at zero
// coverage, and it is the one that reads bytes from a multicast group any
// host on the network can send to.
//
// The refusals are the point. A parser that accepts a truncated header, a
// version it does not implement, or an auth length that runs past the end of
// the datagram hands the rest of the driver a session it invented.
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/Discovery/SAPSessionList.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace AES67;

namespace {

const std::string kSDP =
    "v=0\r\n"
    "o=- 1 1 IN IP4 192.168.1.50\r\n"
    "s=Studio Mic 1\r\n"
    "c=IN IP4 239.1.1.1/32\r\n"
    "t=0 0\r\n"
    "m=audio 5004 RTP/AVP 97\r\n"
    "a=rtpmap:97 L24/48000/8\r\n";

/// A SAP datagram: version 1, `authWords` 32-bit words of authentication
/// data, and `body` as the payload. `deletion` sets the type bit.
std::vector<char> buildSAP(const std::string& body, uint8_t authWords = 0,
                           bool deletion = false, uint8_t version = 1) {
    std::vector<char> packet;
    uint8_t flags = static_cast<uint8_t>(version << 5);
    if (deletion) flags |= 0x04;
    packet.push_back(static_cast<char>(flags));
    packet.push_back(static_cast<char>(authWords));
    packet.push_back(static_cast<char>(0x12));  // message id hash, high
    packet.push_back(static_cast<char>(0x34));  // message id hash, low
    packet.push_back(static_cast<char>(192));   // originating source
    packet.push_back(static_cast<char>(168));
    packet.push_back(static_cast<char>(1));
    packet.push_back(static_cast<char>(50));
    for (int i = 0; i < authWords * 4; ++i) packet.push_back(static_cast<char>(0xAA));
    packet.insert(packet.end(), body.begin(), body.end());
    return packet;
}

SAPAnnouncement parse(const std::vector<char>& packet,
                      const std::string& from = "192.168.1.50") {
    return SAPListener::parseAnnouncement(packet.data(), packet.size(), from);
}

/// An IPv4 originating source as the listener keeps it: ::ffff:a.b.c.d.
std::array<uint8_t, 16> mapped(uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF, a, b, c, d};
}

} // namespace

TEST_CASE("An announcement yields the session it describes") {
    const SAPAnnouncement announced = parse(buildSAP(kSDP));

    CHECK(announced.sessionDescription == kSDP);
    CHECK(announced.sessionName == "Studio Mic 1");
    CHECK(announced.multicastAddress == "239.1.1.1");
    CHECK(announced.port == 5004);
    CHECK(announced.sourceAddress == "192.168.1.50");
    CHECK_FALSE(announced.isDeletion);
}

TEST_CASE("A MIME payload type in front of the SDP is stripped") {
    // RFC 2974 lets the payload start with "application/sdp" and a NUL, and
    // Dante Controller's SapMessages always writes it. The session
    // description we keep has to begin at v=0 regardless.
    std::string body("application/sdp");
    body.push_back('\0');
    body += kSDP;
    const SAPAnnouncement announced = parse(buildSAP(body));
    CHECK(announced.sessionDescription.rfind("v=0", 0) == 0);
    CHECK(announced.sessionDescription.find("application/sdp") == std::string::npos);
    CHECK(announced.sessionName == parse(buildSAP(kSDP)).sessionName);
    CHECK(announced.multicastAddress == parse(buildSAP(kSDP)).multicastAddress);

    // A type with nothing after it is not an announcement.
    std::string bare("application/sdp");
    bare.push_back('\0');
    CHECK(parse(buildSAP(bare)).sessionDescription.empty());
}

TEST_CASE("Identity comes from the header, not from the body") {
    // The message id hash and originating source are what the listener
    // matches an announcement and its later deletion on, so they have to
    // survive a body that carries no name at all.
    const SAPAnnouncement announced = parse(buildSAP(kSDP));
    CHECK(announced.msgIdHash == 0x1234);
    CHECK(announced.originatingSource == mapped(192, 168, 1, 50));

    const std::string nameless =
        "v=0\r\nc=IN IP4 239.1.1.2\r\nm=audio 5006 RTP/AVP 97\r\n";
    const SAPAnnouncement anonymous = parse(buildSAP(nameless));
    CHECK(anonymous.sessionName.empty());
    CHECK(anonymous.msgIdHash == 0x1234);
    CHECK(anonymous.port == 5006);
}

TEST_CASE("A deletion is identified without an SDP body") {
    // A deletion carries identity and often nothing else. Reading it as a
    // malformed announcement is how the listener used to drop them, leaving
    // the session to time out instead of going when told.
    const SAPAnnouncement deletion = parse(buildSAP("", 0, /*deletion=*/true));

    CHECK(deletion.isDeletion);
    CHECK(deletion.msgIdHash == 0x1234);
    CHECK(deletion.originatingSource == mapped(192, 168, 1, 50));
    CHECK(deletion.sessionDescription.empty());
}

TEST_CASE("Authentication data is skipped, not decoded") {
    // The auth block sits between the header and the payload. Its length is
    // the sender's to choose, so the payload offset moves with it.
    const SAPAnnouncement announced = parse(buildSAP(kSDP, /*authWords=*/3));

    CHECK(announced.sessionDescription == kSDP);
    CHECK(announced.port == 5004);
}

TEST_CASE("A datagram that does not add up yields nothing") {
    SAPAnnouncement result;

    // Shorter than the four-byte minimum header.
    const std::vector<char> runt = {0x20, 0x00};
    result = parse(runt);
    CHECK(result.sessionDescription.empty());
    CHECK(result.sessionName.empty());

    // A SAP version this parser does not implement.
    result = parse(buildSAP(kSDP, 0, false, /*version=*/2));
    CHECK(result.sessionDescription.empty());

    // An auth length that runs past the end of the datagram: the payload
    // would start beyond what was received. 255 words is a kilobyte of
    // authentication data the sender never sent.
    std::vector<char> overrun = buildSAP(kSDP, /*authWords=*/255);
    overrun.resize(64);
    result = parse(overrun);
    CHECK(result.sessionDescription.empty());

    // A payload that is not an SDP at all.
    result = parse(buildSAP("this is not a session description"));
    CHECK(result.sessionDescription.empty());

    // A payload too short to be one.
    result = parse(buildSAP("v=0"));
    CHECK(result.sessionDescription.empty());
}

TEST_CASE("Encrypted and compressed announcements are refused") {
    // Neither is supported, and guessing at the bytes behind either flag
    // would mean parsing something other than what was sent.
    std::vector<char> encrypted = buildSAP(kSDP);
    encrypted[0] = static_cast<char>(static_cast<uint8_t>(encrypted[0]) | 0x02);
    CHECK(parse(encrypted).sessionDescription.empty());

    std::vector<char> compressed = buildSAP(kSDP);
    compressed[0] = static_cast<char>(static_cast<uint8_t>(compressed[0]) | 0x01);
    CHECK(parse(compressed).sessionDescription.empty());
}

TEST_CASE("The announcer's address is recorded, never inferred") {
    // The driver compares this against the SDP's own origin before letting
    // an announcement re-point a receiver, so it has to be the address the
    // datagram actually came from rather than anything inside it.
    const SAPAnnouncement announced = parse(buildSAP(kSDP), "10.9.9.9");
    CHECK(announced.sourceAddress == "10.9.9.9");
    CHECK(announced.sessionDescription.find("192.168.1.50") != std::string::npos);
}

TEST_CASE("A body without a trailing newline still parses") {
    // SDP bodies arrive both ways, and the last line is where the media
    // port lives often enough to matter.
    const std::string unterminated =
        "v=0\r\ns=Last Line\r\nc=IN IP4 239.1.1.9\r\nm=audio 5008 RTP/AVP 97";
    const SAPAnnouncement announced = parse(buildSAP(unterminated));

    CHECK(announced.sessionName == "Last Line");
    CHECK(announced.port == 5008);
}

TEST_CASE("NULs after the description are not part of it") {
    // A writer that sends the terminator of its string along with it, right
    // after a last line that has no newline of its own.
    const std::string body =
        "v=0\r\no=- 1 1 IN IP4 192.168.1.50\r\ns=Terminated\r\nc=IN IP4 239.1.1.9/32\r\n"
        "t=0 0\r\nm=audio 5008 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8";
    for (const size_t count : {size_t{1}, size_t{3}}) {
        CAPTURE(count);
        const SAPAnnouncement announced = parse(buildSAP(body + std::string(count, '\0')));
        CHECK(announced.sessionDescription == body);
        CHECK(SDPParser::parseString(announced.sessionDescription).has_value());
        CHECK(announced.port == 5008);
    }
    // Nothing but NULs is nothing.
    CHECK(parse(buildSAP(std::string(12, '\0'))).sessionDescription.empty());
}

TEST_CASE("A multicast connection address keeps the address and drops the TTL") {
    // RFC 4566 SS 5.7: a multicast `c=` line is <address>/<ttl>[/<count>].
    // The whole string used to come out as the address, which no receiver
    // can join -- inet_addr() rejects "239.1.1.1/32".
    const std::string withTtl =
        "v=0\r\ns=TTL\r\nc=IN IP4 239.1.1.7/32\r\nm=audio 5004 RTP/AVP 97\r\n";
    CHECK(parse(buildSAP(withTtl)).multicastAddress == "239.1.1.7");

    const std::string withCount =
        "v=0\r\ns=Layers\r\nc=IN IP4 239.1.1.8/32/4\r\nm=audio 5004 RTP/AVP 97\r\n";
    CHECK(parse(buildSAP(withCount)).multicastAddress == "239.1.1.8");

    // A unicast address carries no suffix and must come through untouched.
    const std::string unicast =
        "v=0\r\ns=Unicast\r\nc=IN IP4 192.168.1.7\r\nm=audio 5004 RTP/AVP 97\r\n";
    CHECK(parse(buildSAP(unicast)).multicastAddress == "192.168.1.7");

    // Same again on the last line of a body with no trailing newline, which
    // used to be parsed by a second copy of this and had the same defect.
    const std::string unterminated =
        "v=0\r\ns=Last\r\nm=audio 5004 RTP/AVP 97\r\nc=IN IP4 239.1.1.9/16";
    CHECK(parse(buildSAP(unterminated)).multicastAddress == "239.1.1.9");
}

TEST_CASE("A media port that is not a number does not become one") {
    const std::string bad = "v=0\r\ns=Bad Port\r\nm=audio nowhere RTP/AVP 97\r\n";
    const SAPAnnouncement announced = parse(buildSAP(bad));

    CHECK(announced.sessionName == "Bad Port");
    CHECK(announced.port == 0);
}


TEST_CASE("A trailing newline changes nothing about what is read") {
    // The last line used to go through its own copy of the parsing, and the
    // two had begun to differ. This is the property that copy made hard to
    // keep: the same description, with and without the final CRLF, says the
    // same thing -- whichever field happens to be last.
    const std::string body =
        "v=0\r\n"
        "o=- 1 1 IN IP4 192.168.1.50\r\n"
        "s=Either Way\r\n"
        "c=IN IP4 239.1.1.11/32\r\n"
        "t=0 0\r\n"
        "m=audio 5006 RTP/AVP 97\r\n"
        "a=rtpmap:97 L24/48000/2";

    const SAPAnnouncement without = parse(buildSAP(body));
    const SAPAnnouncement with = parse(buildSAP(body + "\r\n"));

    CHECK(without.sessionName == with.sessionName);
    CHECK(without.multicastAddress == with.multicastAddress);
    CHECK(without.port == with.port);

    CHECK(with.sessionName == "Either Way");
    CHECK(with.multicastAddress == "239.1.1.11");
    CHECK(with.port == 5006);

    // And with each of the three fields in turn as the unterminated last
    // line, because which one it is used to be what decided whether the
    // second copy knew about it.
    const std::string nameLast =
        "v=0\r\nc=IN IP4 239.1.1.12/32\r\nm=audio 5008 RTP/AVP 97\r\ns=Name Last";
    const SAPAnnouncement named = parse(buildSAP(nameLast));
    CHECK(named.sessionName == "Name Last");
    CHECK(named.multicastAddress == "239.1.1.12");
    CHECK(named.port == 5008);

    const std::string portLast =
        "v=0\r\ns=Port Last\r\nc=IN IP4 239.1.1.13/32\r\nm=audio 5010 RTP/AVP 97";
    const SAPAnnouncement ported = parse(buildSAP(portLast));
    CHECK(ported.sessionName == "Port Last");
    CHECK(ported.multicastAddress == "239.1.1.13");
    CHECK(ported.port == 5010);
}

namespace {

/// The same datagram from an IPv6 announcer: the A bit set and a 16-byte
/// originating source (RFC 2974 sec 3), whose last byte is `host`.
std::vector<char> buildSAPv6(const std::string& body, uint8_t host, uint8_t authWords = 0,
                             bool deletion = false) {
    std::vector<char> packet = buildSAP(body, authWords, deletion);
    packet[0] = static_cast<char>(static_cast<uint8_t>(packet[0]) | 0x10);
    std::vector<char> source = {static_cast<char>(0xFD), 0x12, 0, 0, 0, 0, 0, 0,
                                0, 0, 0, 0, 0, 0, 0, static_cast<char>(host)};
    packet.erase(packet.begin() + 4, packet.begin() + 8);
    packet.insert(packet.begin() + 4, source.begin(), source.end());
    return packet;
}

} // namespace

TEST_CASE("An IPv6 originating source is sixteen bytes of header, not four") {
    const SAPAnnouncement plain = parse(buildSAPv6(kSDP, 1));
    CHECK(plain.sessionDescription == kSDP);
    CHECK(plain.sessionName == "Studio Mic 1");
    CHECK(plain.msgIdHash == 0x1234);

    // With authentication data and a payload type in between as well.
    std::string typed("application/sdp");
    typed.push_back('\0');
    typed += kSDP;
    CHECK(parse(buildSAPv6(typed, 1, /*authWords=*/2)).sessionDescription == kSDP);

    // The IPv4 offset is what it was.
    CHECK(parse(buildSAP(kSDP)).sessionDescription == kSDP);

    // A header cut short inside the address identifies nobody.
    std::vector<char> cut = buildSAPv6("", 1, 0, /*deletion=*/true);
    cut.resize(12);
    CHECK(parse(cut).isDeletion);
    CHECK(parse(cut).msgIdHash == 0);
}

TEST_CASE("Two IPv6 announcers are two, and a deletion names one of them") {
    // Same message id hash and the same leading address bytes: a prefix every
    // host on the network shares, so only the whole address tells them apart.
    const SAPAnnouncement first = parse(buildSAPv6(kSDP, 1));
    const SAPAnnouncement second = parse(buildSAPv6(kSDP, 2));
    CHECK(first.originatingSource != second.originatingSource);

    const SAPAnnouncement goodbye = parse(buildSAPv6("", 1, 0, /*deletion=*/true));
    CHECK(goodbye.isDeletion);
    CHECK(goodbye.msgIdHash == first.msgIdHash);
    CHECK(goodbye.originatingSource == first.originatingSource);
    CHECK(goodbye.originatingSource != second.originatingSource);

    CHECK(SAPListener::sameSession(first, goodbye));
    CHECK_FALSE(SAPListener::sameSession(second, goodbye));

    // An IPv4 announcer whose four bytes end that address is somebody else.
    CHECK(first.originatingSource ==
          std::array<uint8_t, 16>{0xFD, 0x12, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1});
    std::vector<char> packet = buildSAP(kSDP);
    packet[4] = packet[5] = packet[6] = 0;
    packet[7] = 1;
    const SAPAnnouncement lookalike = parse(packet);
    CHECK(lookalike.originatingSource == mapped(0, 0, 0, 1));
    CHECK_FALSE(SAPListener::sameSession(lookalike, first));

    // And an IPv4 one is withdrawn by its own deletion.
    CHECK(SAPListener::sameSession(parse(buildSAP(kSDP)),
                                   parse(buildSAP("", 0, /*deletion=*/true))));
}

TEST_CASE("What another host sends touches nobody's entry") {
    // The hash, the originating source and the text are the sender's to write.
    // Only the address the packet came from is not in it.
    const auto now = std::chrono::steady_clock::now();
    const SAPAnnouncement real = parse(buildSAP(kSDP), "192.168.1.50");
    const SAPAnnouncement copy = parse(buildSAP(kSDP), "198.51.100.9");
    const auto isListed = [&](SAPSessionList& list) {
        const auto& all = list.current(now);
        return std::any_of(all.begin(), all.end(), [](const SAPAnnouncement& one) {
            return one.sourceAddress == "192.168.1.50";
        });
    };
    SAPSessionList list;
    SUBCASE("a copy after the real one") {
        CHECK(list.take(real));
        CHECK(list.take(copy));
        CHECK(isListed(list));
        CHECK(list.current(now).size() == 2);
    }
    SUBCASE("a copy before it") {
        CHECK(list.take(copy));
        CHECK(list.take(real));
        CHECK(isListed(list));
    }
    SUBCASE("a goodbye in its name") {
        list.take(real);
        list.take(parse(buildSAP("", 0, /*deletion=*/true), "198.51.100.9"));
        CHECK(isListed(list));
        list.take(parse(buildSAP("", 0, /*deletion=*/true), "192.168.1.50"));
        CHECK_FALSE(isListed(list));
    }
    SUBCASE("a repeat is still no news") {
        list.take(real);
        CHECK_FALSE(list.take(real));
        CHECK(list.current(now).size() == 1);
    }
}

TEST_CASE("A repeat is what the host said last, said again") {
    const std::string movedSDP = std::string(kSDP).replace(kSDP.find("239.1.1.1"), 9, "239.1.1.9");
    const auto announced = [](const std::string& sdp, uint8_t hash, int second) {
        std::vector<char> packet = buildSAP(sdp);
        packet[2] = 0;
        packet[3] = static_cast<char>(hash);
        SAPAnnouncement heard = parse(packet);
        heard.lastSeen = std::chrono::steady_clock::time_point{} + std::chrono::seconds(second);
        return heard;
    };
    SAPSessionList list;
    SUBCASE("without a hash, another group is news") {
        CHECK(list.take(announced(kSDP, 0, 0)));
        CHECK_FALSE(list.take(announced(kSDP, 0, 30)));
        CHECK(list.take(announced(movedSDP, 0, 60)));
        CHECK_FALSE(list.take(announced(movedSDP, 0, 90)));
        CHECK(list.take(announced(kSDP, 0, 120)));
    }
    SUBCASE("changed and changed back, each under its hash") {
        CHECK(list.take(announced(kSDP, 1, 0)));
        CHECK(list.take(announced(movedSDP, 2, 30)));
        CHECK(list.take(announced(kSDP, 1, 60)));
        CHECK_FALSE(list.take(announced(kSDP, 1, 90)));
        CHECK(list.take(announced(movedSDP, 2, 120)));
    }
    SUBCASE("after its time was over") {
        CHECK(list.take(announced(kSDP, 1, 0)));
        CHECK_FALSE(list.take(announced(kSDP, 1, 300)));
        CHECK(list.take(announced(kSDP, 1, 601)));
    }
    SUBCASE("another session of the same host changes nothing") {
        const std::string second = std::string(movedSDP).replace(movedSDP.find("o=- 1"), 5, "o=- 2");
        CHECK(list.take(announced(kSDP, 1, 0)));
        CHECK(list.take(announced(second, 2, 1)));
        CHECK_FALSE(list.take(announced(kSDP, 1, 30)));
        CHECK_FALSE(list.take(announced(second, 2, 31)));
    }
}

TEST_CASE("In a plant of 250 sessions a repeat is no news") {
    SAPSessionList list;
    const auto begun = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) {
        SAPAnnouncement heard = parse(buildSAP(kSDP), "192.168.1." + std::to_string(i % 250));
        heard.lastSeen = begun + std::chrono::milliseconds(i);
        REQUIRE(list.take(heard) == (i < 250));
    }
    CHECK(list.current(begun).size() == 250);
}

TEST_CASE("Copies from many hosts do not grow the list, nor push a live session out") {
    SAPSessionList list;
    SAPAnnouncement real = parse(buildSAP(kSDP), "192.168.1.50");
    const auto begun = real.lastSeen;
    for (int i = 0; i < 2500; ++i) {
        // Heard twice, and then not before all the others: a flood is faster
        // than any announcer repeats itself.
        if (i < 2) list.take(real);
        SAPAnnouncement copy = parse(buildSAP(kSDP), "198.51." + std::to_string(i / 250) + "." +
                                                         std::to_string(i % 250));
        copy.lastSeen = begun + std::chrono::milliseconds(i);
        list.take(copy);
        const auto& all = list.current(begun);
        REQUIRE(all.size() <= SAPSessionList::kMost);
        REQUIRE(std::any_of(all.begin(), all.end(), [](const SAPAnnouncement& one) {
            return one.sourceAddress == "192.168.1.50";
        }));
    }
    // And all of them go when nobody repeats them.
    CHECK(list.current(begun + SAPListener::kSessionTimeout + std::chrono::seconds(3)).empty());
}

TEST_CASE("Callbacks hear of a repeat, and that it is one") {
    // Whoever keeps a list of its own has to know that a session is still
    // there, and whoever follows changes has to know that there is none.
    const auto toLoopback = [](in_addr_t group) {
        ip_mreq membership{};
        membership.imr_multiaddr.s_addr = group;
        membership.imr_interface.s_addr = htonl(INADDR_LOOPBACK);
        return membership;
    };
    sockaddr_in group{};
    group.sin_family = AF_INET;
    group.sin_port = htons(9875);
    group.sin_addr.s_addr = inet_addr("239.255.255.255");

    // A plain socket beside the listener tells a listener that hears nothing
    // from a loopback that carries no multicast.
    const int ear = ::socket(AF_INET, SOCK_DGRAM, 0);
    REQUIRE(ear >= 0);
    const int on = 1;
    const timeval patience{1, 0};
    const auto membership = toLoopback(group.sin_addr.s_addr);
    sockaddr_in anywhere = group;
    anywhere.sin_addr.s_addr = htonl(INADDR_ANY);
    ::setsockopt(ear, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    ::setsockopt(ear, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
    ::setsockopt(ear, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
    ::setsockopt(ear, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership));
    ::setsockopt(ear, IPPROTO_IP, IP_MULTICAST_IF, &membership.imr_interface,
                 sizeof(membership.imr_interface));
    REQUIRE(::bind(ear, reinterpret_cast<const sockaddr*>(&anywhere), sizeof(anywhere)) == 0);

    std::mutex mutex;
    std::vector<bool> repeats;
    SAPListener listener;
    listener.registerAnnouncementCallback([&](const SAPAnnouncement& heard) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (heard.sessionDescription == kSDP) repeats.push_back(heard.isRepeat);
    });
    REQUIRE(listener.initialize("127.0.0.1"));
    REQUIRE(listener.start());
    const auto count = [&] {
        const std::lock_guard<std::mutex> lock(mutex);
        return repeats.size();
    };

    const std::vector<char> packet = buildSAP(kSDP);
    const std::vector<char> goodbye = buildSAP("", 0, /*deletion=*/true);
    for (const auto* one : {&packet, &packet, &goodbye, &packet}) {
        const size_t before = count();
        (void)::sendto(ear, one->data(), one->size(), 0, reinterpret_cast<const sockaddr*>(&group),
                       sizeof(group));
        char heard[2048];
        if (::recv(ear, heard, sizeof(heard), 0) <= 0) {
            ::close(ear);
            MESSAGE("no multicast over the loopback on this host; nothing was checked");
            return;
        }
        for (int i = 0; one != &goodbye && count() == before && i < 300; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    ::close(ear);
    listener.stop();
    CHECK(repeats == std::vector<bool>{false, true, false});
}

TEST_CASE("A listener that takes over lists what the last one heard, for its time") {
    SAPAnnouncement fresh = parse(buildSAP(kSDP), "192.168.1.50");
    fresh.lastSeen -= SAPListener::kSessionTimeout - std::chrono::seconds(60);
    SAPAnnouncement old = parse(buildSAP(kSDP), "192.168.1.51");
    old.lastSeen -= SAPListener::kSessionTimeout + std::chrono::seconds(1);
    SAPListener listener;
    listener.remember({fresh, old});
    const auto listed = listener.getDiscoveredStreams();
    REQUIRE(listed.size() == 1);
    CHECK(listed[0].sourceAddress == "192.168.1.50");
    CHECK(listed[0].lastSeen == fresh.lastSeen);
}

TEST_CASE("Without a hash, having no name is not a name in common") {
    SAPAnnouncement a;
    a.sourceAddress = "192.168.1.50";
    SAPAnnouncement b = a;
    a.sessionName = b.sessionName = "Studio Mic 1";
    CHECK(SAPListener::sameSession(a, b));
    a.sessionName = b.sessionName = " ";  // RFC 4566 SS 5.3
    CHECK_FALSE(SAPListener::sameSession(a, b));
    a.sessionName = b.sessionName = "";
    CHECK_FALSE(SAPListener::sameSession(a, b));
}

TEST_CASE("Without a hash or a name, a repeat is known by its origin line") {
    const auto announced = [](const std::string& origin, const std::string& from) {
        std::vector<char> packet =
            buildSAP("v=0\r\n" + origin + "s=-\r\nc=IN IP4 239.1.1.1/32\r\nt=0 0\r\n"
                     "m=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n");
        packet[2] = packet[3] = 0;  // RFC 2974 sec 3: no message id hash
        return parse(packet, from);
    };
    const std::string origin = "o=- 7 1 IN IP4 192.168.1.50\r\n";
    const SAPAnnouncement first = announced(origin, "192.168.1.50");
    REQUIRE_FALSE(first.sessionDescription.empty());

    CHECK(SAPListener::sameSession(first, announced(origin, "192.168.1.50")));
    // The version is not part of who it is: it moves with every change.
    CHECK(SAPListener::sameSession(
        first, announced("o=- 7 2 IN IP4 192.168.1.50\r\n", "192.168.1.50")));

    for (const std::string other : {"o=- 8 1 IN IP4 192.168.1.50\r\n",
                                    "o=me 7 1 IN IP4 192.168.1.50\r\n",
                                    "o=- 7 1 IN IP4 192.168.1.51\r\n"}) {
        CAPTURE(other);
        CHECK_FALSE(SAPListener::sameSession(first, announced(other, "192.168.1.50")));
    }
    CHECK_FALSE(SAPListener::sameSession(first, announced(origin, "192.168.1.51")));
    // Two that say nothing of where they come from have nothing in common.
    CHECK_FALSE(SAPListener::sameSession(announced("", "192.168.1.50"),
                                         announced("", "192.168.1.50")));
}

TEST_CASE("The first audio media is what an announcement is listed under") {
    const std::string video =
        "m=video 6000 RTP/AVP 112\r\nc=IN IP4 239.99.99.99/32\r\na=rtpmap:112 raw/90000\r\n";

    std::string body;
    SUBCASE("video after") { body = kSDP + video; }
    SUBCASE("a second audio after") {
        body = kSDP + "m=audio 5010 RTP/AVP 97\r\nc=IN IP4 239.1.1.2/32\r\n"
                      "a=rtpmap:97 L24/48000/2\r\n";
    }
    SUBCASE("video before") {
        body = "v=0\r\no=- 1 1 IN IP4 192.168.1.50\r\ns=Studio Mic 1\r\n"
               "c=IN IP4 239.1.1.1/32\r\nt=0 0\r\n" + video +
               "m=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n";
    }
    SUBCASE("in a description the parser itself does not take") {
        // No rtpmap: not a stream to open, still a session to list.
        body = "v=0\r\ns=Studio Mic 1\r\nc=IN IP4 239.1.1.1/32\r\n" + video +
               "m=audio 5004 RTP/AVP 97\r\n" + video;
    }

    const SAPAnnouncement announced = parse(buildSAP(body));
    CHECK(announced.sessionName == "Studio Mic 1");
    CHECK(announced.multicastAddress == "239.1.1.1");
    CHECK(announced.port == 5004);
}

TEST_CASE("Listed address and port are real ones or absent") {
    const SAPAnnouncement odd =
        parse(buildSAP("v=0\r\ns=Odd\r\nc=IN IP4 IP4\r\nm=audio 70000 RTP/AVP 97\r\n"));
    CHECK(odd.sessionName == "Odd");
    CHECK(odd.multicastAddress.empty());
    CHECK(odd.port == 0);
}
