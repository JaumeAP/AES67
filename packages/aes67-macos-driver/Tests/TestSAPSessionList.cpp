//
// TestSAPSessionList.cpp
// AES67 macOS Driver
//
// What of all that is announced is news. A sink follows its source on news, so
// a repeat taken for news makes it try again, and news taken for a repeat
// leaves it on a group nobody sends to.
//
//   the same session is  | and now comes    | session id | it is
//   ---------------------+------------------+------------+---------
//   not listed, or over  | any description  | any        | news
//   listed               | another          | any        | news
//   listed               | the same         | any        | a repeat
//   listed and overtaken | the same         | not 0      | news
//   listed and overtaken,| the same         | 0 or no o= | a repeat
//    by one still listed |                  | line       |
//   listed and overtaken,| the same         | 0 or no o= | news
//    by one that is gone |                  | line       |
//   listed, and one of   | the same         | 0 or no o= | a repeat
//    another name, and   |                  | line       |
//    at another group or |                  |            |
//    port, is new or gone|                  |            |
//   listed, and another  | the same         | any        | news, once
//    of its name given up|                  |            |
//   given up for another | the same         | any        | a repeat
//    of its name, still  |                  |            |
//    announced           |                  |            |
//   given up for another | the same         | any        | news
//    of its name, itself |                  |            |
//    gone or given up    |                  |            |
//
// "The same session" is what SAPListener::sameSession() says: one host, one
// originating source and one hash, and without a hash one name. News overtakes
// whatever else its host said, under other hashes, of the session its o= line
// names. An id of 0 names none, nor does a line that is missing: there one of
// the same name is overtaken, and one at the same address and port, which is
// one entry of the directory. It may still be a second session of the host's,
// so as long as the one that came last is announced, all are taken to be there.
//
// A session is given up when its host announces another one in its place and
// has been silent about it for more than three of its own announcement
// intervals, and 90 s at least. That counts as gone, though it is still listed.
//
// A deletion, and what is listed of the same host:
//
//   both have a hash | they agree        | it goes, and with an id that is not 0
//                    |                   |  what it or its like had overtaken
//   both have a hash | none agrees, one  | any version before the one it names
//                    |  o= line, an id   |
//                    |  that is not 0    |
//   both have a hash | any other         | nothing goes
//   one has none     | one o= line, an   | that version goes, and any before it
//                    |  id that is not 0 |
//   one has none     | any other         | nothing goes
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/SAPSessionList.h"
#include "NetworkEngine/Discovery/SAPToDirectory.h"
#include "support/SapPacket.h"

#include <chrono>
#include <string>
#include <vector>

using namespace AES67;

namespace {

constexpr std::chrono::steady_clock::time_point kBegun{};

/// The description of a session, at 239.1.1.<group>. Without an id it has no o=
/// line.
std::string sdp(int group, const std::string& id = "1", const std::string& name = "Studio Mic 1") {
    const std::string origin = id.empty() ? "" : "o=- " + id + " 1 IN IP4 192.168.1.50\r\n";
    return "v=0\r\n" + origin + "s=" + name +
           "\r\nc=IN IP4 239.1.1." + std::to_string(group) +
           "/32\r\nt=0 0\r\nm=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n";
}

SAPAnnouncement heard(int second, uint8_t hash, const std::string& description,
                      const std::string& from = "192.168.1.50") {
    const std::string packet =
        TestSupport::sapPacket(hash, description, /*deletion=*/description.empty());
    SAPAnnouncement one = SAPListener::parseAnnouncement(packet.data(), packet.size(), from);
    one.lastSeen = kBegun + std::chrono::seconds(second);
    return one;
}

} // namespace

TEST_CASE("A repeat is what the host said last, said again") {
    SAPSessionList list;
    SUBCASE("without a hash, another group is news") {
        CHECK(list.take(heard(0, 0, sdp(1))));
        CHECK_FALSE(list.take(heard(30, 0, sdp(1))));
        CHECK(list.take(heard(60, 0, sdp(9))));
        CHECK_FALSE(list.take(heard(90, 0, sdp(9))));
        CHECK(list.take(heard(120, 0, sdp(1))));
    }
    SUBCASE("changed and changed back, each under its hash") {
        CHECK(list.take(heard(0, 1, sdp(1))));
        CHECK(list.take(heard(30, 2, sdp(9))));
        CHECK(list.take(heard(60, 1, sdp(1))));
        CHECK_FALSE(list.take(heard(90, 1, sdp(1))));
        CHECK(list.take(heard(120, 2, sdp(9))));
        CHECK_FALSE(list.take(heard(150, 2, sdp(9))));
    }
    SUBCASE("after its time was over") {
        CHECK(list.take(heard(0, 1, sdp(1))));
        CHECK_FALSE(list.take(heard(3600, 1, sdp(1))));
        CHECK(list.take(heard(7201, 1, sdp(1))));
    }
    SUBCASE("another session of the same host changes nothing") {
        CHECK(list.take(heard(0, 1, sdp(1))));
        CHECK(list.take(heard(1, 2, sdp(9, "2"))));
        CHECK_FALSE(list.take(heard(30, 1, sdp(1))));
        CHECK_FALSE(list.take(heard(31, 2, sdp(9, "2"))));
    }
    SUBCASE("nor does one that another host announces") {
        CHECK(list.take(heard(0, 1, sdp(1))));
        CHECK(list.take(heard(1, 2, sdp(9), "198.51.100.9")));
        CHECK_FALSE(list.take(heard(30, 1, sdp(1))));
    }
    SUBCASE("the same description under two hashes") {
        CHECK(list.take(heard(0, 1, sdp(1))));
        CHECK(list.take(heard(1, 2, sdp(1))));
        CHECK_FALSE(list.take(heard(30, 1, sdp(1))));
        CHECK_FALSE(list.take(heard(31, 2, sdp(1))));
    }
}

TEST_CASE("A sender that withdraws a change and goes back is followed back") {
    for (const std::string id : {"1", "0"}) {
        CAPTURE(id);
        SAPSessionList list;
        CHECK(list.take(heard(0, 1, sdp(1, id))));
        CHECK(list.take(heard(30, 2, sdp(9, id))));
        list.withdraw(heard(40, 2, ""));
        CHECK(list.take(heard(60, 1, sdp(1, id))));
        CHECK_FALSE(list.take(heard(90, 1, sdp(1, id))));
        // The first one withdrawn, and then the second: neither is there.
        CHECK(list.take(heard(100, 2, sdp(9, id))));
        list.withdraw(heard(110, 1, ""));
        CHECK_FALSE(list.take(heard(120, 2, sdp(9, id))));
        list.withdraw(heard(130, 2, ""));
        CHECK(list.current(kBegun + std::chrono::seconds(130)).empty());
        CHECK(list.take(heard(140, 1, sdp(1, id))));
    }
}

TEST_CASE("With a session id of 0, going back is noticed when the change was given up") {
    std::string changed;
    SUBCASE("to another group") { changed = sdp(9, "0"); }
    SUBCASE("to another name at the same one") { changed = sdp(1, "0", "Studio Mic 2"); }
    SAPSessionList list;
    int second = 0;
    const auto first = [&] { return list.take(heard(second, 1, sdp(1, "0"))); };
    CHECK(first());
    // The change is announced twice, and then the first one again. It is news
    // when three intervals of the change have passed.
    for (const int interval : {30, 300}) {
        CAPTURE(interval);
        second += interval;
        CHECK(list.take(heard(second, 2, changed)));
        second += interval;
        CHECK_FALSE(list.take(heard(second, 2, changed)));
        for (int i = 0; i < 3; ++i) {
            second += interval;
            CHECK_FALSE(first());
        }
        second += interval;
        CHECK(first());
        second += interval;
        CHECK_FALSE(first());
    }
}

TEST_CASE("How often a session is announced is told by its second announcement") {
    // Until then it is the period of RFC 2974 sec 3.1 for all that is listed,
    // 300 s, or that of what it came in place of.
    SAPSessionList list;
    int until = 0;
    SUBCASE("nothing is known: three times 300 s") {
        CHECK(list.take(heard(0, 1, sdp(1, "0"))));
        until = 960;
    }
    SUBCASE("the one before was announced every 30 s") {
        CHECK(list.take(heard(-30, 1, sdp(1, "0"))));
        CHECK_FALSE(list.take(heard(0, 1, sdp(1, "0"))));
        until = 150;
    }
    CHECK(list.take(heard(30, 2, sdp(9, "0"))));
    for (int second = 60; second < until; second += 30) {
        CHECK_FALSE(list.take(heard(second, 1, sdp(1, "0"))));
    }
    CHECK(list.take(heard(until, 1, sdp(1, "0"))));
}

TEST_CASE("A host may be silent for three intervals of a session, and 90 s at least") {
    const auto limitOf = [](int interval) {
        return std::chrono::duration_cast<std::chrono::seconds>(
                   sapSilenceLimit(std::chrono::seconds(interval))).count();
    };
    CHECK(limitOf(1) == 90);
    CHECK(limitOf(30) == 90);
    CHECK(limitOf(31) == 93);
    CHECK(limitOf(300) == 900);

    // RFC 2974 sec 3.1: max(300; 8 * ads * size / 4000) seconds.
    SAPSessionTimeout all;
    CHECK(all.period().count() == 300);
    for (int i = 0; i < 400; ++i) all.add(std::string(976, 'x'));
    CHECK(all.period().count() == 800);
    for (int i = 0; i < 1600; ++i) all.add(std::string(976, 'x'));
    CHECK(all.period().count() == 2000);
}

TEST_CASE("Two sessions of one name that are both announced are news once each") {
    // Every announcement is sent to both SAP groups, which is no interval, and
    // sec 3.1 has each one moved by up to a third of the period.
    for (const int period : {30, 300}) {
        for (const bool haveIds : {false, true}) {
            CAPTURE(period);
            CAPTURE(haveIds);
            const std::string one = sdp(1, haveIds ? "1" : "0");
            const std::string other = sdp(9, haveIds ? "2" : "0");
            SAPSessionList list;
            const auto isNews = [&](int second, uint8_t hash, const std::string& description) {
                SAPAnnouncement each = heard(second, hash, description);
                const bool isFirstNews = list.take(each);
                each.lastSeen += std::chrono::milliseconds(5);
                CHECK_FALSE(list.take(each));
                return isFirstNews;
            };
            CHECK(isNews(0, 1, one));
            CHECK(isNews(period / 2, 2, other));
            int second = period;
            for (int round = 0; round < 30; ++round) {
                CHECK_FALSE(isNews(second, 1, one));
                CHECK_FALSE(isNews(second + period / 2, 2, other));
                second += round % 3 == 0 ? period : round % 3 == 1 ? 2 * period / 3 : 4 * period / 3;
            }
            for (const SAPAnnouncement& still : list.current(kBegun + std::chrono::seconds(second))) {
                // Neither was given up: only an id of 0 leaves the one before
                // overtaken, as the same session with another description.
                CHECK(still.isOvertaken == (!haveIds && still.msgIdHash == 1));
            }
        }
    }
}

TEST_CASE("A sender that chose a new id, and one that goes back to the old one, are followed") {
    SAPSessionList list;
    const auto takeOld = [&](int second) { return list.take(heard(second, 1, sdp(1, "1"))); };
    const auto takeNew = [&](int second) { return list.take(heard(second, 2, sdp(9, "2"))); };
    CHECK(takeOld(0));
    CHECK_FALSE(takeOld(30));
    CHECK(takeNew(60));
    CHECK_FALSE(takeNew(90));
    CHECK_FALSE(takeNew(120));
    // The host has been silent about the old one for more than 90 s: whoever
    // went by it is told of the new one again, once.
    CHECK(takeNew(150));
    CHECK_FALSE(takeNew(180));

    SUBCASE("back to the old one, when the new one is given up") {
        for (const int second : {210, 240, 270}) CHECK_FALSE(takeOld(second));
        CHECK(takeOld(300));
        CHECK_FALSE(takeOld(330));
    }
    SUBCASE("back to the old one at once, when the new one is withdrawn") {
        list.withdraw(heard(200, 2, ""));
        CHECK(takeOld(210));
        CHECK_FALSE(takeOld(240));
    }
    SUBCASE("a change of the old one is news at once, and so is undoing it") {
        CHECK(list.take(heard(210, 3, sdp(5, "1"))));
        CHECK(takeOld(240));
        CHECK_FALSE(takeOld(270));
    }
}

TEST_CASE("A session is over after ten announcement periods or an hour, the greater") {
    // RFC 2974 sec 4, with the period of sec 3.1: max(300; 8 * ads * size / 4000)
    // seconds. A packet is 24 bytes of header and MIME type, and a description.
    const auto timeoutOf = [](int sessions, size_t packetSize) {
        SAPSessionTimeout timeout;
        for (int i = 0; i < sessions; ++i) timeout.add(std::string(packetSize - 24, 'x'));
        return timeout.value().count();
    };
    CHECK(timeoutOf(0, 500) == 3600);
    CHECK(timeoutOf(1, 500) == 3600);
    CHECK(timeoutOf(360, 500) == 3600);  // a period of 360 s
    CHECK(timeoutOf(361, 500) == 3610);
    CHECK(timeoutOf(1000, 500) == 10000);
    // No more than a full list of the 1000 bytes that sec 6 recommends at most.
    CHECK(timeoutOf(1000, 999) == 19980);
    CHECK(timeoutOf(1000, 1000) == 20000);
    CHECK(timeoutOf(1000, 1900) == 20000);

    SAPSessionList list;
    std::string longOne = sdp(1) + "i=";
    longOne.resize(976, 'x');
    for (int host = 0; host < 400; ++host) {  // 400 packets of 1000 bytes: 800 s
        const std::string from =
            "10.0." + std::to_string(host / 250) + "." + std::to_string(host % 250);
        CHECK(list.take(heard(0, 1, longOne, from)));
    }
    CHECK(list.current(kBegun + std::chrono::seconds(8000)).size() == 400);
    CHECK(list.current(kBegun + std::chrono::seconds(8001)).empty());
}

TEST_CASE("Two sessions of one host that chose no id are both there") {
    std::string second;
    SUBCASE("of two names") { second = sdp(9, "0", "Studio Mic 2"); }
    SUBCASE("of one name") { second = sdp(9, "0"); }
    SUBCASE("at one address and port") { second = sdp(1, "0", "Studio Mic 2"); }
    SAPSessionList list;
    CHECK(list.take(heard(0, 1, sdp(1, "0"))));
    CHECK(list.take(heard(1, 2, second)));
    for (int time = 30; time < 1000; time += 30) {
        CHECK_FALSE(list.take(heard(time, 1, sdp(1, "0"))));
        CHECK_FALSE(list.take(heard(time + 1, 2, second)));
    }
}

TEST_CASE("With no session id, a new name that is withdrawn is followed back") {
    for (const std::string id : {"0", ""}) {
        CAPTURE(id);
        SAPSessionList list;
        CHECK(list.take(heard(0, 1, sdp(1, id))));
        CHECK(list.take(heard(30, 2, sdp(1, id, "Studio Mic 2"))));
        list.withdraw(heard(40, 2, ""));
        CHECK(list.take(heard(60, 1, sdp(1, id))));
        CHECK_FALSE(list.take(heard(90, 1, sdp(1, id))));
    }
}

TEST_CASE("With no session id, the directory follows what is announced at each place") {
    // The first of nine sessions, and then three steps, each of them one of the
    // nine announced or withdrawn: three names at each of three places, which
    // differ in the group or in the port. The directory tells them apart by
    // place and the list by name too. A place where nothing is announced any
    // more has no entry.
    std::string id;
    SUBCASE("it is 0") { id = "0"; }
    SUBCASE("there is no o= line") {}
    struct Place {
        int group;
        std::string port;
    };
    std::vector<SAPAnnouncement> all;
    for (const Place& place : {Place{1, "5004"}, Place{1, "5006"}, Place{2, "5004"}}) {
        for (const std::string name : {"Mic 1", "Mic 2", "Mic 3"}) {
            std::string description = sdp(place.group, id, name);
            description.replace(description.find("5004"), 4, place.port);
            all.push_back(heard(0, static_cast<uint8_t>(all.size() + 1), description));
        }
    }
    const int kinds = static_cast<int>(all.size());
    const int steps = 2 * kinds;  // announce one of them, or withdraw it
    int areInTurns = 0;    // orders after which repeats go on being news
    int areOutOfDate = 0;  // entries that show what is not announced there now
    for (int order = 0; order < steps * steps * steps; ++order) {
        SAPSessionList list;
        SessionDirectory directory;
        std::vector<bool> isThere(all.size(), false);
        int second = 0;
        const auto announce = [&](int which) {
            SAPAnnouncement one = all[static_cast<size_t>(which)];
            one.lastSeen = kBegun + std::chrono::seconds(++second);
            one.isRepeat = !list.take(one);
            offerAnnouncement(directory, one);
            return !one.isRepeat;
        };
        const auto announceAll = [&] {
            bool isAnyNews = false;
            for (int which = 0; which < kinds; ++which) {
                if (isThere[static_cast<size_t>(which)] && announce(which)) isAnyNews = true;
            }
            return isAnyNews;
        };
        isThere[0] = true;
        announce(0);
        for (int rest = order, i = 0; i < 3; ++i, rest /= steps) {
            const int which = rest % steps % kinds;
            isThere[static_cast<size_t>(which)] = rest % steps < kinds;
            if (isThere[static_cast<size_t>(which)]) {
                announce(which);
            } else {
                for (const SAPAnnouncement& one :
                     list.withdraw(heard(++second, static_cast<uint8_t>(which + 1), ""))) {
                    offerAnnouncement(directory, one);
                }
            }
        }
        announceAll();
        if (announceAll()) ++areInTurns;
        for (const DiscoveredSessionEntry& entry :
             directory.sessions(kBegun + std::chrono::seconds(second))) {
            bool isSaid = false;
            for (size_t which = 0; which < all.size(); ++which) {
                if (isThere[which] && all[which].sessionDescription == entry.sessionDescription) {
                    isSaid = true;
                }
            }
            if (!isSaid) ++areOutOfDate;
        }
    }
    CHECK(areInTurns == 0);
    CHECK(areOutOfDate == 0);
}

TEST_CASE("A deletion removes the version it names and tells what ended") {
    // RFC 2974 sec 6: the payload is the o= line of the announcement to delete.
    // The version of the session is the third field of that line.
    const auto version = [](int number, int group, const std::string& id = "7") {
        return "v=0\r\no=- " + id + " " + std::to_string(number) +
               " IN IP4 192.168.1.50\r\ns=Studio Mic 1\r\nc=IN IP4 239.1.1." +
               std::to_string(group) +
               "/32\r\nt=0 0\r\nm=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n";
    };
    const auto goodbye = [](uint8_t hash, const std::string& line,
                            const std::string& from = "192.168.1.50") {
        const std::string packet = TestSupport::sapPacket(hash, line, /*deletion=*/true);
        SAPAnnouncement one = SAPListener::parseAnnouncement(packet.data(), packet.size(), from);
        one.lastSeen = kBegun + std::chrono::seconds(60);
        return one;
    };
    const auto left = [](SAPSessionList& list) {
        return list.current(kBegun + std::chrono::seconds(60)).size();
    };
    const std::string line2 = "o=- 7 2 IN IP4 192.168.1.50\r\n";
    SAPSessionList list;

    SUBCASE("without a hash, by its o= line alone") {
        for (const std::string& end : {std::string(), std::string(1, '\0')}) {
            CHECK(list.take(heard(0, 0, version(2, 1))));
            const auto ended = list.withdraw(goodbye(0, line2 + end));
            REQUIRE(ended.size() == 1);
            CHECK(ended.front().isDeletion);
            CHECK_FALSE(ended.front().isRepeat);
            CHECK(ended.front().sessionDescription == version(2, 1));
            CHECK(ended.front().multicastAddress == "239.1.1.1");
            CHECK(left(list) == 0);
        }
    }
    SUBCASE("without one, of an announcement that had one, with its MIME type") {
        CHECK(list.take(heard(0, 5, version(2, 1))));
        CHECK(list.withdraw(goodbye(0, "application/sdp" + std::string(1, '\0') + line2)).size() ==
              1);
        CHECK(left(list) == 0);
    }
    SUBCASE("without one, an older version is not the one that is announced now") {
        CHECK(list.take(heard(0, 0, version(3, 1))));
        CHECK(list.withdraw(goodbye(0, line2)).empty());
        CHECK(left(list) == 1);
    }
    SUBCASE("without one, not another session, nor one of an id that names none") {
        CHECK(list.take(heard(0, 0, version(2, 1))));
        CHECK(list.withdraw(goodbye(0, "o=- 8 2 IN IP4 192.168.1.50\r\n")).empty());
        CHECK(list.withdraw(goodbye(0, "o=- 7 2 IN IP4 192.168.1.51\r\n")).empty());
        CHECK(list.withdraw(goodbye(0, "")).empty());
        CHECK(left(list) == 1);
        SAPSessionList unnamed;
        CHECK(unnamed.take(heard(0, 0, version(2, 1, "0"))));
        CHECK(unnamed.withdraw(goodbye(0, "o=- 0 2 IN IP4 192.168.1.50\r\n")).empty());
        CHECK(left(unnamed) == 1);
    }
    SUBCASE("another host withdraws nothing") {
        CHECK(list.take(heard(0, 0, version(2, 1))));
        CHECK(list.withdraw(goodbye(0, line2, "198.51.100.9")).empty());
        CHECK(left(list) == 1);
    }
    SUBCASE("by its hash, and a second copy of it does not touch what came after") {
        CHECK(list.take(heard(0, 1, version(2, 1))));
        CHECK(list.take(heard(30, 2, version(2, 9))));  // a sender that counts no versions
        for (int copy = 0; copy < 2; ++copy) {
            // It left the list, and the session goes on under the other hash.
            CHECK(list.withdraw(goodbye(1, line2)).empty());
            CHECK(left(list) == 1);
        }
        CHECK(list.withdraw(goodbye(2, line2)).size() == 1);
        CHECK(left(list) == 0);
    }
    SUBCASE("withdrawn after a change, though the one before was not") {
        CHECK(list.take(heard(0, 1, version(1, 1))));
        CHECK(list.take(heard(30, 2, version(2, 9))));
        // By its hash or by its o= line, it is one session that ended.
        for (const uint8_t hash : {uint8_t{2}, uint8_t{0}}) {
            CAPTURE(hash);
            SAPSessionList one = list;
            const auto ended = one.withdraw(goodbye(hash, line2));
            REQUIRE(ended.size() == 1);
            CHECK(ended.front().multicastAddress == "239.1.1.9");
            CHECK(left(one) == 0);
        }
    }
    SUBCASE("withdrawn after a change by a sender that counts no versions") {
        CHECK(list.take(heard(0, 1, version(1, 1))));
        CHECK(list.take(heard(30, 2, version(1, 9))));
        CHECK(list.withdraw(goodbye(2, "o=- 7 1 IN IP4 192.168.1.50\r\n")).size() == 1);
        CHECK(left(list) == 0);
    }
    SUBCASE("the one before is withdrawn, of a sender that began its versions again") {
        CHECK(list.take(heard(0, 1, version(100, 1))));
        CHECK(list.take(heard(30, 2, version(5, 9))));
        CHECK(list.withdraw(goodbye(1, "o=- 7 100 IN IP4 192.168.1.50\r\n")).empty());
        const auto still = list.current(kBegun + std::chrono::seconds(60));
        REQUIRE(still.size() == 1);
        CHECK(still.front().sessionDescription == version(5, 9));
    }
    SUBCASE("by a hash that was not heard, the versions before the one it names") {
        // sec 5: the payload says which session it is, and not the hash.
        CHECK(list.take(heard(0, 1, version(1, 1))));
        CHECK(list.withdraw(goodbye(9, "o=- 8 2 IN IP4 192.168.1.50\r\n")).empty());
        CHECK(list.withdraw(goodbye(9, "o=- 7 1 IN IP4 192.168.1.50\r\n")).empty());
        CHECK(list.withdraw(goodbye(9, line2, "198.51.100.9")).empty());
        CHECK(left(list) == 1);
        const auto ended = list.withdraw(goodbye(9, line2));
        REQUIRE(ended.size() == 1);
        CHECK(ended.front().sessionDescription == version(1, 1));
        CHECK(left(list) == 0);
    }
    SUBCASE("by its hash, with an older version and a newer one listed") {
        CHECK(list.take(heard(0, 1, version(1, 1))));
        CHECK(list.take(heard(10, 2, version(2, 5))));
        CHECK(list.take(heard(20, 3, version(3, 9))));
        CHECK(list.withdraw(goodbye(2, line2)).empty());
        const auto still = list.current(kBegun + std::chrono::seconds(60));
        REQUIRE(still.size() == 1);
        CHECK(still.front().sessionDescription == version(3, 9));
    }
    SUBCASE("with an id of 0, two names at one address and port are one entry") {
        const std::string mic1 = sdp(1, "0");
        const std::string mic2 = sdp(1, "0", "Studio Mic 2");
        CHECK(list.take(heard(0, 1, mic1)));
        CHECK(list.take(heard(1, 2, mic2)));
        SUBCASE("which goes on when the first name is withdrawn") {
            CHECK(list.withdraw(goodbye(1, "")).empty());
            CHECK(left(list) == 1);
        }
        SUBCASE("which ends with the last name, until the first is said again") {
            const auto ended = list.withdraw(goodbye(2, ""));
            REQUIRE(ended.size() == 1);
            CHECK(ended.front().sessionDescription == mic2);
            CHECK(left(list) == 1);
            CHECK(list.take(heard(70, 1, mic1)));
        }
    }
}

TEST_CASE("With a session id of 0, a session of another name changes nothing") {
    const std::string mic1 = sdp(1, "0");
    const std::string mic2 = sdp(2, "0", "Studio Mic 2");
    SAPSessionList list;
    CHECK(list.take(heard(0, 1, mic1)));
    CHECK(list.take(heard(1, 2, mic2)));
    SUBCASE("when it ends") {
        list.withdraw(heard(10, 2, ""));
        CHECK_FALSE(list.take(heard(30, 1, mic1)));
    }
    SUBCASE("while it is there and the first one changes and goes back") {
        CHECK(list.take(heard(30, 3, sdp(9, "0"))));
        CHECK_FALSE(list.take(heard(31, 2, mic2)));
        list.withdraw(heard(40, 3, ""));
        CHECK(list.take(heard(60, 1, mic1)));
        CHECK_FALSE(list.take(heard(61, 2, mic2)));
        CHECK_FALSE(list.take(heard(90, 1, mic1)));
    }
}

TEST_CASE("A new session has its place in a full list, and what is over has none") {
    const auto from = [](int host, const std::string& description, uint8_t hash, int second) {
        return heard(second, hash, description,
                     "10.0." + std::to_string(host / 250) + "." + std::to_string(host % 250));
    };
    constexpr int kFull = static_cast<int>(SAPSessionList::kMost);
    constexpr int kNew = kFull + 1;
    SAPSessionList list;
    SUBCASE("a thousand live ones") {
        for (int i = 0; i < 2 * kFull; ++i) list.take(from(i % kFull, sdp(1), 1, i / kFull));
        CHECK(list.take(from(kNew, sdp(1), 1, 10)));
        CHECK_FALSE(list.take(from(kNew, sdp(1), 1, 40)));
        CHECK(list.current(kBegun + std::chrono::seconds(40)).size() == SAPSessionList::kMost);
    }
    SUBCASE("a thousand that one host made up, each heard twice") {
        for (int i = 0; i < 2 * kFull; ++i) {
            const std::string name = "Made up " + std::to_string(i / 2);
            list.take(heard(0, 0, sdp(1, std::to_string(i / 2 + 1), name), "198.51.100.9"));
        }
        for (int second = 30; second < 300; second += 30) {
            for (int host = 0; host < 5; ++host) {
                REQUIRE(list.take(from(host, sdp(1), 1, second)) == (second == 30));
            }
        }
        CHECK(list.current(kBegun + std::chrono::seconds(300)).size() == SAPSessionList::kMost);
    }
    SUBCASE("no more than one live host has, among a thousand heard once") {
        for (int i = 0; i < 16; ++i) {
            const std::string stream = sdp(i + 1, std::to_string(i + 1), "Mic " + std::to_string(i));
            list.take(heard(0, static_cast<uint8_t>(i + 1), stream));
            list.take(heard(1, static_cast<uint8_t>(i + 1), stream));
        }
        for (int i = 0; i < 2 * kFull; ++i) list.take(from(i, sdp(1), 1, 2));
        for (int i = 0; i < 16; ++i) {
            const std::string stream = sdp(i + 1, std::to_string(i + 1), "Mic " + std::to_string(i));
            CHECK_FALSE(list.take(heard(30, static_cast<uint8_t>(i + 1), stream)));
        }
    }
    SUBCASE("a thousand that are over, in a list nobody reads") {
        for (int i = 0; i < 2 * kFull; ++i) list.take(from(i % kFull, sdp(1), 1, i / kFull));
        CHECK(list.take(from(kNew, sdp(1), 1, 4000)));
        CHECK_FALSE(list.take(from(kNew, sdp(1), 1, 4030)));
        // As of then, nothing had expired: what is gone was dropped by take().
        CHECK(list.current(kBegun).size() == 1);
    }
    SUBCASE("250 senders that change, each time under a new hash") {
        for (int hour = 0; hour < 6; ++hour) {
            for (int repeat = 0; repeat < 3; ++repeat) {
                for (int host = 0; host < 250; ++host) {
                    const auto one = from(host, sdp(hour + 1), static_cast<uint8_t>(hour + 1),
                                          hour * 3600 + repeat * 30);
                    REQUIRE(list.take(one) == (repeat == 0));
                }
            }
        }
    }
}
