//
// TestSessionDirectory.cpp
// AES67 macOS Driver
//
// The one list every discoverer arrives at.
//
// What matters here is that the same session found two ways is one entry.
// SAP and RTSP see overlapping halves of a network -- a RAVENNA sender
// registers a service and may never announce, a Dante box in AES67 mode
// announces and registers nothing, and plenty of gear does both -- so a
// directory that keyed on how a session was heard would show the same flow
// twice and let someone subscribe to it twice.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/SessionDirectory.h"

#include <algorithm>
#include <chrono>
#include <string>

using namespace AES67;

namespace {

const std::string kSdp =
    "v=0\r\n"
    "o=- 1311738121 1 IN IP4 192.168.1.50\r\n"
    "s=Studio Mic 1\r\n"
    "c=IN IP4 239.69.0.1/32\r\n"
    "t=0 0\r\n"
    "m=audio 5004 RTP/AVP 97\r\n"
    "a=rtpmap:97 L24/48000/8\r\n";

/// The same session as kSdp, one version later and with a line added --
/// what an announcer sends after someone changes its configuration.
const std::string kSdpUpdated =
    "v=0\r\n"
    "o=- 1311738121 2 IN IP4 192.168.1.50\r\n"
    "s=Studio Mic 1\r\n"
    "c=IN IP4 239.69.0.1/32\r\n"
    "t=0 0\r\n"
    "m=audio 5004 RTP/AVP 97\r\n"
    "a=rtpmap:97 L24/48000/8\r\n"
    "a=framecount:48\r\n";

DiscoveredSessionEntry entry(const std::string& sdp, DiscoverySource source,
                             const std::string& name = "Studio Mic 1") {
    DiscoveredSessionEntry session;
    session.sessionName = name;
    session.sourceAddress = "192.168.1.50";
    session.multicastAddress = "239.69.0.1";
    session.port = 5004;
    session.sessionDescription = sdp;
    session.sources = {source};
    return session;
}

} // namespace

TEST_CASE("A session's identity is its origin, not its description") {
    // Same session, later version, extra attribute: one identity.
    CHECK(SessionDirectory::identityOf(kSdp, "239.69.0.1", 5004) ==
          SessionDirectory::identityOf(kSdpUpdated, "239.69.0.1", 5004));

    // Different origin, same destination: two sessions. Two senders
    // configured onto one address is a fault worth seeing, not one to hide
    // by merging them.
    const std::string other =
        "v=0\r\no=- 999 1 IN IP4 192.168.1.77\r\ns=Other\r\n"
        "c=IN IP4 239.69.0.1/32\r\nm=audio 5004 RTP/AVP 97\r\n";
    CHECK(SessionDirectory::identityOf(kSdp, "239.69.0.1", 5004) !=
          SessionDirectory::identityOf(other, "239.69.0.1", 5004));

    // No usable o= line: the destination is the identity, so the same flow
    // announced twice is still one entry.
    const std::string noOrigin = "v=0\r\ns=No Origin\r\nm=audio 5004 RTP/AVP 97\r\n";
    CHECK(SessionDirectory::identityOf(noOrigin, "239.69.0.1", 5004) ==
          SessionDirectory::identityOf(noOrigin, "239.69.0.1", 5004));
    CHECK(SessionDirectory::identityOf(noOrigin, "239.69.0.1", 5004) !=
          SessionDirectory::identityOf(noOrigin, "239.69.0.2", 5004));
}

TEST_CASE("One session heard two ways is one entry that knows both") {
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP));
    directory.offer(entry(kSdp, DiscoverySource::RTSP));

    REQUIRE(directory.size() == 1);
    const DiscoveredSessionEntry session = directory.sessions().front();
    CHECK(session.sources.size() == 2);
    CHECK(session.heardBy(DiscoverySource::SAP));
    CHECK(session.heardBy(DiscoverySource::RTSP));
    CHECK_FALSE(session.heardBy(DiscoverySource::NMOS));

    // Heard again by a route already known: still one source each.
    directory.offer(entry(kSdp, DiscoverySource::SAP));
    CHECK(directory.sessions().front().sources.size() == 2);
}

TEST_CASE("Another host's announcement does not change what the origin's said") {
    DiscoveredSessionEntry copied = entry(kSdpUpdated, DiscoverySource::SAP, "Not It");
    copied.sourceAddress = "198.51.100.9";
    copied.multicastAddress = "239.66.6.6";

    const auto begun = std::chrono::steady_clock::now();
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP), begun);
    directory.offer(copied, begun + std::chrono::seconds(200));
    REQUIRE(directory.size() == 1);
    CHECK(directory.sessions(begun).front().multicastAddress == "239.69.0.1");
    CHECK(directory.sessions(begun).front().sourceAddress == "192.168.1.50");
    CHECK(directory.sessions(begun).front().sessionDescription == kSdp);
    // Nor does it keep a session alive that its sender no longer announces.
    CHECK(directory.sessions(begun + std::chrono::seconds(301)).empty());

    // Nor once the session was described over RTSP, at another address of its
    // sender's than the o= line names.
    DiscoveredSessionEntry described = entry(kSdp, DiscoverySource::RTSP);
    described.sourceAddress = "192.168.2.50";
    directory.offer(entry(kSdp, DiscoverySource::SAP), begun);
    directory.offer(described, begun);
    directory.offer(copied, begun);
    CHECK(directory.sessions(begun).front().multicastAddress == "239.69.0.1");
    CHECK(directory.sessions(begun).front().sourceAddress == "192.168.2.50");
    directory.offer(entry(kSdp, DiscoverySource::SAP), begun);
    CHECK(directory.sessions(begun).front().sourceAddress == "192.168.1.50");
    CHECK(directory.sessions(begun + std::chrono::seconds(301)).empty());

    // Heard first, it stands until the origin itself is heard.
    directory.offer(copied);
    CHECK(directory.sessions().front().multicastAddress == "239.66.6.6");
    directory.offer(entry(kSdp, DiscoverySource::SAP));
    CHECK(directory.sessions().front().multicastAddress == "239.69.0.1");
}

TEST_CASE("A sender that names itself otherwise is followed to its new address") {
    // RFC 4566 sec 5.2 takes a host name in the o= line, and senders with two
    // interfaces write the address of the other one.
    for (const std::string origin : {"mic.example.net", "192.168.2.50"}) {
        CAPTURE(origin);
        const std::string sdp =
            std::string(kSdp).replace(kSdp.find("192.168.1.50"), 12, origin);
        DiscoveredSessionEntry moved = entry(sdp, DiscoverySource::SAP);
        moved.sourceAddress = "192.168.1.60";
        moved.multicastAddress = "239.69.0.2";
        SessionDirectory directory;
        directory.offer(entry(sdp, DiscoverySource::SAP));
        directory.offer(moved);
        REQUIRE(directory.size() == 1);
        CHECK(directory.sessions().front().sourceAddress == "192.168.1.60");
        CHECK(directory.sessions().front().multicastAddress == "239.69.0.2");
    }
}

TEST_CASE("A session with no name is listed by where its audio is") {
    // RFC 4566 sec 5.3 writes "s= " for a session with no meaningful name, and
    // a list entry called " " is a blank row nobody can tell from the next.
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP, " "));
    CHECK(directory.sessions().front().sessionName == "239.69.0.1:5004");

    // A route that knows a name supplies it, and one that does not leaves it.
    directory.offer(entry(kSdp, DiscoverySource::RTSP, "Studio Mic 1"));
    CHECK(directory.sessions().front().sessionName == "Studio Mic 1");
    directory.offer(entry(kSdp, DiscoverySource::SAP, " "));
    CHECK(directory.sessions().front().sessionName == "Studio Mic 1");
}

TEST_CASE("A session with no name is listed by where its audio is now") {
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP, " "));

    DiscoveredSessionEntry moved = entry(kSdpUpdated, DiscoverySource::SAP, " ");
    moved.multicastAddress = "239.69.0.2";
    moved.port = 5006;
    directory.offer(moved);

    REQUIRE(directory.size() == 1);
    CHECK(directory.sessions().front().sessionName == "239.69.0.2:5006");
}

TEST_CASE("Two different sessions stay two") {
    SessionDirectory directory;
    DiscoveredSessionEntry second = entry(kSdp, DiscoverySource::SAP, "Studio Mic 2");
    second.sessionDescription =
        "v=0\r\no=- 22 1 IN IP4 192.168.1.51\r\ns=Studio Mic 2\r\n"
        "c=IN IP4 239.69.0.2/32\r\nm=audio 5006 RTP/AVP 97\r\n";
    second.multicastAddress = "239.69.0.2";
    second.port = 5006;

    directory.offer(entry(kSdp, DiscoverySource::SAP));
    directory.offer(second);
    CHECK(directory.size() == 2);
}

TEST_CASE("The newer description replaces the older one") {
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP));
    directory.offer(entry(kSdpUpdated, DiscoverySource::RTSP));

    REQUIRE(directory.size() == 1);
    const DiscoveredSessionEntry session = directory.sessions().front();
    // Subscribing has to use what the sender says now: the added
    // a=framecount is the difference between locking and not, for the gear
    // that reads it.
    CHECK(session.sessionDescription.find("a=framecount:48") != std::string::npos);
}

TEST_CASE("A repeat keeps a session and does not take its description back") {
    const auto start = std::chrono::steady_clock::now();
    DiscoveredSessionEntry repeat = entry(kSdp, DiscoverySource::SAP);
    repeat.isRepeat = true;
    DiscoveredSessionEntry described = entry(kSdpUpdated, DiscoverySource::RTSP);
    described.multicastAddress = "239.69.0.2";

    SessionDirectory directory;
    directory.offer(described, start);
    directory.offer(repeat, start + std::chrono::seconds(200));
    const auto listed = directory.sessions(start + std::chrono::seconds(450));
    REQUIRE(listed.size() == 1);
    CHECK(listed.front().sessionDescription == kSdpUpdated);
    CHECK(listed.front().multicastAddress == "239.69.0.2");
    CHECK(listed.front().heardBy(DiscoverySource::SAP));

    // Of a session that is not listed any more, or never was, it is all there
    // is to go by.
    directory.offer(repeat, start + std::chrono::seconds(501));
    CHECK(directory.sessions(start + std::chrono::seconds(501)).front().sessionDescription == kSdp);
}

TEST_CASE("What has expired does not refuse who is heard now") {
    const auto start = std::chrono::steady_clock::now();
    DiscoveredSessionEntry elsewhere = entry(kSdpUpdated, DiscoverySource::SAP);
    elsewhere.sourceAddress = "192.168.1.51";
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP), start);
    directory.offer(elsewhere, start + std::chrono::seconds(301));
    const auto listed = directory.sessions(start + std::chrono::seconds(301));
    REQUIRE(listed.size() == 1);
    CHECK(listed.front().sourceAddress == "192.168.1.51");
}

TEST_CASE("A session that stops being refreshed is swept") {
    SessionDirectory directory;
    const auto start = std::chrono::steady_clock::now();
    directory.offer(entry(kSdp, DiscoverySource::SAP), start);

    CHECK(directory.sessions(start + std::chrono::seconds(299)).size() == 1);
    CHECK(directory.sessions(start + std::chrono::seconds(301)).empty());
}

TEST_CASE("A plant of 250 sessions is listed whole") {
    SessionDirectory directory;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 1000; ++i) {
        DiscoveredSessionEntry one = entry(kSdp, DiscoverySource::SAP);
        one.identity = "session " + std::to_string(i % 250);
        directory.offer(one, start + std::chrono::milliseconds(i));
        REQUIRE(directory.size() == static_cast<size_t>(std::min(i + 1, 250)));
    }
}

TEST_CASE("One-shot sessions do not grow the directory, nor push a live one out") {
    SessionDirectory directory;
    const auto start = std::chrono::steady_clock::now();
    for (int i = 0; i < 2500; ++i) {
        const auto now = start + std::chrono::milliseconds(i);
        // Heard twice, and then not before all the others: a flood is faster
        // than any announcer repeats itself.
        if (i < 2) directory.offer(entry(kSdp, DiscoverySource::SAP), now);
        DiscoveredSessionEntry once = entry(kSdp, DiscoverySource::SAP, "Once");
        once.identity = "once " + std::to_string(i);
        directory.offer(once, now);
        REQUIRE(directory.size() <= SessionDirectory::kMost);
    }
    const auto listed = directory.sessions(start);
    CHECK(std::count_if(listed.begin(), listed.end(), [](const DiscoveredSessionEntry& one) {
              return one.sessionName == "Studio Mic 1";
          }) == 1);
    // What has expired goes when the next is heard, though nobody reads.
    directory.offer(entry(kSdp, DiscoverySource::SAP, "Later"), start);
    DiscoveredSessionEntry late = entry(kSdp, DiscoverySource::SAP, "Late");
    late.identity = "late";
    directory.offer(late, start + std::chrono::seconds(303));
    CHECK(directory.size() == 1);
}

TEST_CASE("A refresh from either route keeps a session alive") {
    SessionDirectory directory;
    const auto start = std::chrono::steady_clock::now();
    directory.offer(entry(kSdp, DiscoverySource::SAP), start);
    directory.offer(entry(kSdp, DiscoverySource::RTSP), start + std::chrono::seconds(200));

    // Refreshed at 200 s, so at 450 s it is still inside the timeout the
    // second sighting started.
    CHECK(directory.sessions(start + std::chrono::seconds(450)).size() == 1);
    CHECK(directory.sessions(start + std::chrono::seconds(550)).empty());
}

TEST_CASE("A discoverer that knows a session is gone can say so") {
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP));
    const std::string identity = directory.sessions().front().identity;

    CHECK(directory.forget(identity));
    CHECK(directory.size() == 0);
    CHECK_FALSE(directory.forget(identity));
}

TEST_CASE("Every source has a name the Manager app can show") {
    CHECK(std::string(discoverySourceName(DiscoverySource::SAP)) == "sap");
    CHECK(std::string(discoverySourceName(DiscoverySource::RTSP)) == "rtsp");
    CHECK(std::string(discoverySourceName(DiscoverySource::NMOS)) == "nmos");
}
