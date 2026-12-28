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
// What an announcement over SAP does to the entry of the same identity. The
// identity is what the o= line says, and with a session id of 0 the destination
// too, so there a change of the group is another entry. "Settled" is an entry
// whose host is known: told by the host its o= line names, or heard over RTSP
// as well. What is news and what a repeat is in TestSAPSessionList.cpp.
//
//   the entry   | heard from           | news                | repeat
//   ------------+----------------------+---------------------+---------------
//   none, or    | anybody              | a new entry         | a new entry
//   expired     |                      |                     |
//   settled     | the listed host      | replaces            | keeps it alive
//   settled     | the o= line's host   | replaces            | keeps it alive
//   settled     | another              | nothing             | nothing
//   not settled | the listed host      | replaces            | keeps it alive
//   not settled | the o= line's host   | takes the entry     | takes the entry
//   not settled | another, the listed  | nothing             | nothing
//               | one within 90 s      |                     |
//   not settled | another, after that  | takes the entry     | takes the entry
//
//   "Replaces" leaves what the news does not say as it was, a name for one.
//   Whoever takes the entry leaves nothing of the other host's.
//
//   A host name or another interface's address in the o= line, and none at
//   all, are all "not settled". What is offered over RTSP always replaces.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/SAPToDirectory.h"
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
    CHECK(directory.sessions(begun + std::chrono::seconds(3601)).empty());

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
    CHECK(directory.sessions(begun + std::chrono::seconds(3601)).empty());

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
        for (const bool isRepeat : {false, true}) {
            CAPTURE(origin);
            CAPTURE(isRepeat);
            const std::string sdp =
                std::string(kSdp).replace(kSdp.find("192.168.1.50"), 12, origin);
            DiscoveredSessionEntry before = entry(sdp, DiscoverySource::SAP);
            DiscoveredSessionEntry moved = before;
            moved.sourceAddress = "192.168.1.60";
            moved.multicastAddress = "239.69.0.2";
            SessionDirectory directory;
            const auto start = std::chrono::steady_clock::now();
            const auto after = [start](int seconds) { return start + std::chrono::seconds(seconds); };
            const auto listed = [&](int second) {
                const auto all = directory.sessions(after(second));
                REQUIRE(all.size() == 1);
                return all.front().sourceAddress + " " + all.front().multicastAddress;
            };
            directory.offer(before, start);
            before.isRepeat = moved.isRepeat = isRepeat;

            // One forged packet beside the sender's own does nothing, and
            // neither do many: only the listed host keeps the entry.
            directory.offer(before, after(30));
            directory.offer(moved, after(31));
            CHECK(listed(31) == "192.168.1.50 239.69.0.1");
            directory.offer(moved, after(120));
            CHECK(listed(120) == "192.168.1.50 239.69.0.1");
            // The listed one is silent for more than 90 s: it is the other now.
            directory.offer(moved, after(121));
            CHECK(listed(121) == "192.168.1.60 239.69.0.2");
            // It comes back, or the other was a forgery sent once.
            directory.offer(before, after(151));
            directory.offer(before, after(211));
            CHECK(listed(211) == "192.168.1.60 239.69.0.2");
            directory.offer(before, after(212));
            CHECK(listed(212) == "192.168.1.50 239.69.0.1");
            // Described over RTSP it is settled, and nobody else has a say.
            directory.offer(entry(sdp, DiscoverySource::RTSP), after(213));
            directory.offer(moved, after(400));
            CHECK(listed(400) == "192.168.1.50 239.69.0.1");
        }
    }
}

TEST_CASE("The origin itself takes its session from whoever announced it first") {
    DiscoveredSessionEntry copied = entry(kSdpUpdated, DiscoverySource::SAP);
    copied.sourceAddress = "198.51.100.9";
    copied.multicastAddress = "239.66.6.6";
    DiscoveredSessionEntry real = entry(kSdp, DiscoverySource::SAP);
    real.isRepeat = true;
    const auto start = std::chrono::steady_clock::now();
    SessionDirectory directory;
    directory.offer(copied, start);
    directory.offer(real, start);
    CHECK(directory.sessions(start).front().sourceAddress == "192.168.1.50");
    CHECK(directory.sessions(start).front().sessionDescription == kSdp);
}

TEST_CASE("Whoever takes an entry leaves nothing of the other host's") {
    DiscoveredSessionEntry forged = entry(kSdpUpdated, DiscoverySource::SAP, "Not It");
    forged.sourceAddress = "198.51.100.9";
    forged.multicastAddress = "239.66.6.6";
    forged.port = 6666;
    forged.ptpDomain = 6;
    // RFC 4566 sec 5.3: a session with no name of its own.
    DiscoveredSessionEntry real = entry(kSdp, DiscoverySource::SAP, " ");
    real.port = 0;
    const auto start = std::chrono::steady_clock::now();
    SessionDirectory directory;
    directory.offer(forged, start);
    const std::string identity = directory.sessions(start).front().identity;
    directory.offer(real, start + std::chrono::seconds(1));
    REQUIRE(directory.size() == 1);
    const DiscoveredSessionEntry listed = directory.sessions(start).front();
    CHECK(listed.sessionName.find("Not It") == std::string::npos);
    CHECK(listed.multicastAddress == "239.69.0.1");
    CHECK(listed.port == 0);
    CHECK(listed.ptpDomain == 0);
    CHECK(listed.identity == identity);
    CHECK(listed.lastSeen == start + std::chrono::seconds(1));
    CHECK(listed.isRefreshed);
}

TEST_CASE("The origin's repeat keeps an entry that RTSP described and changes nothing") {
    // Known over RTSP under another address of the sender's, with news in it.
    DiscoveredSessionEntry described = entry(kSdpUpdated, DiscoverySource::RTSP);
    described.sourceAddress = "192.168.2.50";
    described.multicastAddress = "239.69.0.2";
    DiscoveredSessionEntry repeat = entry(kSdp, DiscoverySource::SAP);
    repeat.isRepeat = true;
    const auto start = std::chrono::steady_clock::now();
    SessionDirectory directory;
    directory.offer(described, start);
    directory.offer(repeat, start + std::chrono::seconds(200));
    const auto listed = directory.sessions(start + std::chrono::seconds(450));
    REQUIRE(listed.size() == 1);
    CHECK(listed.front().sessionDescription == kSdpUpdated);
    CHECK(listed.front().sourceAddress == "192.168.2.50");
    CHECK(listed.front().multicastAddress == "239.69.0.2");
}

TEST_CASE("Sessions whose senders chose no id are told apart by where they are") {
    const auto withoutId = [](const std::string& group, const std::string& from) {
        DiscoveredSessionEntry one =
            entry("v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=Studio Mic 1\r\nc=IN IP4 " + group +
                      "/32\r\nt=0 0\r\nm=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n",
                  DiscoverySource::SAP);
        one.sourceAddress = from;
        one.multicastAddress = group;
        return one;
    };
    const auto start = std::chrono::steady_clock::now();
    const auto after = [start](int seconds) { return start + std::chrono::seconds(seconds); };
    SessionDirectory directory;
    directory.offer(withoutId("239.69.0.1", "192.168.1.50"), start);
    SUBCASE("of two hosts") {
        directory.offer(withoutId("239.69.0.2", "192.168.1.60"), start);
        CHECK(directory.size() == 2);
    }
    SUBCASE("two of one host") {
        directory.offer(withoutId("239.69.0.2", "192.168.1.50"), start);
        CHECK(directory.size() == 2);
    }
    SUBCASE("one that changes its group: the one it was goes in its time") {
        for (int second = 30; second <= 3630; second += 30) {
            directory.offer(withoutId("239.69.0.2", "192.168.1.50"), after(second));
        }
        const auto listed = directory.sessions(after(3630));
        REQUIRE(listed.size() == 1);
        CHECK(listed.front().multicastAddress == "239.69.0.2");
    }
    SUBCASE("one heard over RTSP as well is one") {
        DiscoveredSessionEntry described = withoutId("239.69.0.1", "192.168.1.50");
        described.sources = {DiscoverySource::RTSP};
        directory.offer(described, start);
        REQUIRE(directory.size() == 1);
        CHECK(directory.sessions(start).front().sources.size() == 2);
    }
    SUBCASE("another host with the same one has to wait for the first") {
        directory.offer(withoutId("239.69.0.1", "192.168.1.60"), after(90));
        CHECK(directory.sessions(after(90)).front().sourceAddress == "192.168.1.50");
        directory.offer(withoutId("239.69.0.1", "192.168.1.60"), after(91));
        REQUIRE(directory.size() == 1);
        CHECK(directory.sessions(after(91)).front().sourceAddress == "192.168.1.60");
    }
}

TEST_CASE("An announcement reaches the directory with all it says") {
    // Of the hand-over only: what the listener reads is in TestSAPListener.cpp.
    SAPAnnouncement heard;
    heard.sessionDescription = kSdp;
    heard.origin = SessionDirectory::originOf(kSdp);  // as the listener does
    heard.sourceAddress = "192.168.1.50";
    heard.sessionName = "Studio Mic 1";
    heard.multicastAddress = "239.69.0.1";
    heard.port = 5004;
    heard.ptpDomain = 3;
    heard.lastSeen = std::chrono::steady_clock::now();
    SessionDirectory directory;
    offerAnnouncement(directory, heard);
    const auto now = heard.lastSeen;
    REQUIRE(directory.sessions(now).size() == 1);
    const DiscoveredSessionEntry listed = directory.sessions(now).front();
    CHECK(listed.sessionDescription == kSdp);
    CHECK(listed.sourceAddress == "192.168.1.50");
    CHECK(listed.sessionName == "Studio Mic 1");
    CHECK(listed.multicastAddress == "239.69.0.1");
    CHECK(listed.port == 5004);
    CHECK(listed.ptpDomain == 3);
    CHECK(listed.sources == std::vector<DiscoverySource>{DiscoverySource::SAP});
    CHECK(listed.lastSeen == now);

    // A repeat is offered as one, and does not take back what RTSP said.
    DiscoveredSessionEntry described = entry(kSdpUpdated, DiscoverySource::RTSP);
    directory.offer(described, now);
    heard.isRepeat = true;
    offerAnnouncement(directory, heard);
    CHECK(directory.sessions(now).front().sessionDescription == kSdpUpdated);
    heard.isRepeat = false;
    offerAnnouncement(directory, heard);
    CHECK(directory.sessions(now).front().sessionDescription == kSdp);

    SAPAnnouncement nothing;
    offerAnnouncement(directory, nothing);
    CHECK(directory.size() == 1);
    heard.isDeletion = true;
    offerAnnouncement(directory, heard);
    CHECK(directory.size() == 0);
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

TEST_CASE("The PTP domain of a session is the one its newest description has") {
    SessionDirectory directory;
    DiscoveredSessionEntry session = entry(kSdp, DiscoverySource::SAP);
    session.ptpDomain = 5;
    directory.offer(session);
    REQUIRE(directory.sessions().front().ptpDomain == 5);

    // Back to 0, which is a domain and not the lack of one.
    directory.offer(entry(kSdpUpdated, DiscoverySource::SAP));
    REQUIRE(directory.size() == 1);
    CHECK(directory.sessions().front().ptpDomain == 0);

    // What describes nothing says nothing of it.
    directory.offer(session);
    DiscoveredSessionEntry bare = entry("", DiscoverySource::RTSP);
    bare.identity = directory.sessions().front().identity;
    directory.offer(bare);
    CHECK(directory.sessions().front().ptpDomain == 5);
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
    directory.offer(repeat, start + std::chrono::seconds(3801));
    CHECK(directory.sessions(start + std::chrono::seconds(3801)).front().sessionDescription ==
          kSdp);
}

TEST_CASE("What has expired does not refuse who is heard now") {
    const auto start = std::chrono::steady_clock::now();
    DiscoveredSessionEntry elsewhere = entry(kSdpUpdated, DiscoverySource::SAP);
    elsewhere.sourceAddress = "192.168.1.51";
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP), start);
    directory.offer(elsewhere, start + std::chrono::seconds(3601));
    const auto listed = directory.sessions(start + std::chrono::seconds(3601));
    REQUIRE(listed.size() == 1);
    CHECK(listed.front().sourceAddress == "192.168.1.51");
}

TEST_CASE("A session that stops being refreshed is swept") {
    const auto start = std::chrono::steady_clock::now();
    const auto listed = [start](const SessionDirectory& directory, int second) {
        return directory.sessions(start + std::chrono::seconds(second)).size();
    };
    SUBCASE("heard over SAP, after the hour of RFC 2974 sec 4") {
        SessionDirectory directory;
        directory.offer(entry(kSdp, DiscoverySource::SAP), start);
        CHECK(listed(directory, 3600) == 1);
        CHECK(listed(directory, 3601) == 0);
    }
    SUBCASE("in a large plant, after ten times the period of sec 3.1") {
        // 400 packets of 1000 bytes, 24 of them before the description: at
        // 4000 bit/s a period is 800 s.
        SessionDirectory directory;
        DiscoveredSessionEntry one = entry(kSdp, DiscoverySource::SAP);
        one.sessionDescription.resize(976, 'x');
        for (int i = 0; i < 400; ++i) {
            one.identity = "session " + std::to_string(i);
            directory.offer(one, start);
        }
        CHECK(listed(directory, 8000) == 400);
        CHECK(listed(directory, 8001) == 0);
    }
    SUBCASE("known over RTSP only, which nobody announces, after five minutes") {
        SessionDirectory directory;
        directory.offer(entry(kSdp, DiscoverySource::RTSP), start);
        CHECK(listed(directory, 300) == 1);
        CHECK(listed(directory, 301) == 0);
    }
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

TEST_CASE("In a full directory a new session is listed") {
    SessionDirectory directory;
    const auto start = std::chrono::steady_clock::now();
    const int most = static_cast<int>(SessionDirectory::kMost);
    for (int i = 0; i < 2 * most; ++i) {
        DiscoveredSessionEntry one = entry(kSdp, DiscoverySource::SAP, "Live");
        one.identity = "session " + std::to_string(i % most);
        directory.offer(one, start + std::chrono::milliseconds(i));
    }
    REQUIRE(directory.size() == SessionDirectory::kMost);
    directory.offer(entry(kSdp, DiscoverySource::SAP, "New"), start + std::chrono::seconds(5));
    const auto listed = directory.sessions(start + std::chrono::seconds(5));
    CHECK(listed.size() == SessionDirectory::kMost);
    CHECK(listed.back().sessionName == "New");
}

TEST_CASE("What one host makes up does not keep the sessions of others out") {
    SessionDirectory directory;
    const auto start = std::chrono::steady_clock::now();
    DiscoveredSessionEntry madeUp = entry(kSdp, DiscoverySource::SAP, "Made up");
    madeUp.sourceAddress = "198.51.100.9";
    for (int i = 0; i < 2 * static_cast<int>(SessionDirectory::kMost); ++i) {
        madeUp.identity = "made up " + std::to_string(i / 2);  // each heard twice
        directory.offer(madeUp, start);
    }
    for (int i = 0; i < 5; ++i) {
        DiscoveredSessionEntry live = entry(kSdp, DiscoverySource::SAP, "Live");
        live.identity = "live " + std::to_string(i);
        live.sourceAddress = "192.168.1." + std::to_string(50 + i);
        directory.offer(live, start + std::chrono::seconds(30));
    }
    const auto listed = directory.sessions(start + std::chrono::seconds(30));
    CHECK(listed.size() == SessionDirectory::kMost);
    CHECK(std::count_if(listed.begin(), listed.end(), [](const DiscoveredSessionEntry& one) {
              return one.sessionName == "Live";
          }) == 5);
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
    directory.offer(late, start + std::chrono::seconds(4000));
    CHECK(directory.size() == 1);
}

TEST_CASE("A refresh from either route keeps a session alive") {
    SessionDirectory directory;
    const auto start = std::chrono::steady_clock::now();
    directory.offer(entry(kSdp, DiscoverySource::SAP), start);
    directory.offer(entry(kSdp, DiscoverySource::RTSP), start + std::chrono::seconds(200));

    // Refreshed at 200 s, so at 3800 s it is still inside the timeout the
    // second sighting started.
    CHECK(directory.sessions(start + std::chrono::seconds(3800)).size() == 1);
    CHECK(directory.sessions(start + std::chrono::seconds(3801)).empty());
}

TEST_CASE("A discoverer that knows a session is gone can say so") {
    SessionDirectory directory;
    directory.offer(entry(kSdp, DiscoverySource::SAP));
    const std::string identity = directory.sessions().front().identity;

    CHECK(directory.forget(identity, "192.168.1.50"));
    CHECK(directory.size() == 0);
    CHECK_FALSE(directory.forget(identity, "192.168.1.50"));
}

TEST_CASE("Only the host of a session withdraws it") {
    SessionDirectory directory;
    DiscoveredSessionEntry one = entry(kSdp, DiscoverySource::SAP);
    // Told of by another address of the sender's than its o= line names.
    one.sourceAddress = "192.168.2.50";
    directory.offer(one);
    const std::string identity = directory.sessions().front().identity;
    CHECK_FALSE(directory.forget(identity, "198.51.100.9"));
    CHECK(directory.size() == 1);
    SUBCASE("the one that is listed") { CHECK(directory.forget(identity, "192.168.2.50")); }
    SUBCASE("the one its o= line names") { CHECK(directory.forget(identity, "192.168.1.50")); }
    CHECK(directory.size() == 0);
}

TEST_CASE("Every source has a name the Manager app can show") {
    CHECK(std::string(discoverySourceName(DiscoverySource::SAP)) == "sap");
    CHECK(std::string(discoverySourceName(DiscoverySource::RTSP)) == "rtsp");
    CHECK(std::string(discoverySourceName(DiscoverySource::NMOS)) == "nmos");
}
