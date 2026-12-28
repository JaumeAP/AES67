//
// TestSAPSessionList.cpp
// AES67 macOS Driver
//
// What of all that is announced is news, and what is announced now. A sink goes
// by the second, so what is listed too long leaves it on a group nobody sends
// to, and what is not listed cannot be followed.
//
//   the same session is  | and now comes   | it is
//   ---------------------+-----------------+----------------------------------
//   not listed, or over  | any description | news
//   listed               | another         | news
//   announced            | the same        | a repeat; news when one that it is
//                        |                 |  in place of has just been given up
//   overtaken, given up  | the same        | news, and it is announced again
//
// "The same session" is what SAPListener::sameSession() says: one host, one
// originating source and one hash, and without a hash one name and one o= line,
// of which an id of 0 leaves the name.
//
// News overtakes what else its host said, under other hashes, of the same
// session: the one its o= line names. With the same line, version included, and
// two names they are two. An id of 0 names none, nor does a line that is
// missing: there one of the same name is overtaken. An overtaken one that is
// announced again overtakes in turn when the line names the session and the name
// is the same. Otherwise it may be a second session of the host's, and both are
// announced.
//
// One session is in place of another of its host when a receiver goes by the
// same thing for both, which is the name, or when both are one entry of the
// directory. It is given up when one in its place is announced after too long a
// silence (SAPSilence). When it is withdrawn, what is announced of its entry is
// news at once.
//
// What a receiver does with the list is in TestSinkRepoint.cpp, and in
// TestDescriptionSource.cpp for the Linux service.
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
//   both have a hash | that deletion was | nothing goes
//                    |  heard before     |
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/SAPSessionList.h"
#include "NetworkEngine/Discovery/SAPToDirectory.h"
#include "support/SapPacket.h"

#include <algorithm>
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
    for (const int interval : {30, 300}) {
        CAPTURE(interval);
        SAPSessionList list;
        int second = 0;
        const auto take = [&](uint8_t hash, const std::string& description) {
            second += interval;
            return list.take(heard(second, hash, description));
        };
        const std::string first = sdp(1, "0");
        CHECK(take(1, first));
        CHECK(take(2, changed));
        for (int i = 0; i < 4; ++i) take(2, changed);
        // Again the first one, which is news if the change overtook it or it was
        // given up, and once more when three intervals of the change have passed.
        const bool isGone = list.current(kBegun + std::chrono::seconds(second)).size() == 1;
        CHECK(take(1, first) == isGone);
        CHECK(list.current(kBegun + std::chrono::seconds(second)).size() == 2);
        CHECK_FALSE(take(1, first));
        CHECK_FALSE(take(1, first));
        CHECK(take(1, first));
        CHECK(list.current(kBegun + std::chrono::seconds(second)).size() == 1);
        CHECK_FALSE(take(1, first));
    }
}

TEST_CASE("A host is silent for too long after three intervals of a session, and 90 s at least") {
    // `intervals` are those the session was announced at. Gives after how many
    // seconds the silence is too long, with the host heard every `step` of them.
    const auto limitOf = [](const std::vector<int>& intervals, int step, int copyAfter = 0) {
        const std::chrono::seconds period = SAPSessionTimeout().period();  // 300 s
        auto now = kBegun;
        SAPSilence silence(now);
        for (const int interval : intervals) {
            now += std::chrono::seconds(interval);
            silence.end(now);
            if (copyAfter != 0) silence.end(now + std::chrono::seconds(copyAfter));
        }
        int second = 0;
        while (!silence.isTooLong(period)) {
            silence.goOn(std::chrono::seconds(step), period);
            second += step;
        }
        return second;
    };
    CHECK(limitOf({30, 30, 30, 30}, 1) == 91);
    CHECK(limitOf({5, 5, 5, 5, 5, 5, 5, 5}, 1) == 91);
    CHECK(limitOf({31, 31, 31, 31}, 1) == 94);
    CHECK(limitOf({300, 300, 300, 300}, 1) == 901);
    // The longest of the last four.
    CHECK(limitOf({400, 200, 200, 200}, 1) == 1201);
    CHECK(limitOf({400, 200, 200, 200, 200}, 1) == 601);
    // The predicted period at least, until there are four.
    CHECK(limitOf({}, 1) == 901);
    CHECK(limitOf({30, 30, 30}, 1) == 901);
    CHECK(limitOf({30, 400, 30}, 1) == 1201);
    // A copy to the other SAP group is no announcement of its own.
    CHECK(limitOf({300, 300, 300, 300}, 1, 2) == 901);
    CHECK(limitOf({300, 300, 300, 300}, 1, 9) == 901);
    // Whatever time the host was not heard for is one interval at most.
    CHECK(limitOf({30, 30, 30, 30}, 1000) == 4 * 1000);
    CHECK(limitOf({300, 300, 300, 300}, 30) == 930);
    // Before the timeout, which is an hour or ten periods.
    CHECK(limitOf({3500, 3500, 3500, 3500}, 1) == 2701);

    // Announced again, it is not silent any more.
    SAPSilence silence(kBegun);
    for (int i = 0; i < 4; ++i) silence.goOn(std::chrono::seconds(300), std::chrono::seconds(300));
    CHECK(silence.isTooLong(std::chrono::seconds(300)));
    silence.end(kBegun + std::chrono::seconds(1200));
    CHECK_FALSE(silence.isTooLong(std::chrono::seconds(300)));
}

TEST_CASE("The announcement period grows with what is announced") {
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
                // With no id the second was taken for the first one changed, until
                // that is heard again.
                CHECK(isNews(second, 1, one) == (round == 0 && !haveIds));
                CHECK_FALSE(isNews(second + period / 2, 2, other));
                CHECK(list.current(kBegun + std::chrono::seconds(second)).size() == 2);
                second += round % 3 == 0 ? period : round % 3 == 1 ? 2 * period / 3 : 4 * period / 3;
            }
        }
    }
}

TEST_CASE("Two sessions with one o= line and two names are two sessions") {
    std::string second = sdp(9, "1", "Studio Mic 2");
    bool isRenamed = false;
    SUBCASE("version and all") {}
    SUBCASE("but for the version, as if it were one that was renamed") {
        second.replace(second.find("o=- 1 1"), 7, "o=- 1 2");
        isRenamed = true;
    }
    SAPSessionList list;
    for (int round = 0; round < 40; ++round) {
        const int time = 30 * round;
        CAPTURE(time);
        // Renamed, the first is known to be there when it is heard again.
        CHECK(list.take(heard(time, 1, sdp(1))) == (round == 0 || (round == 1 && isRenamed)));
        CHECK(list.take(heard(time, 2, second)) == (round == 0));
        CHECK(list.current(kBegun + std::chrono::seconds(time)).size() ==
              (round == 0 && isRenamed ? 1 : 2));
    }
}

TEST_CASE("A withdrawn session is told of once, with what its entry shows then") {
    // An entry of the directory is, with an id of 0, what is sent to one place.
    SAPSessionList list;
    CHECK(list.take(heard(0, 1, sdp(1, "0"))));
    CHECK(list.take(heard(1, 2, sdp(1, "0", "Studio Mic 2"))));
    CHECK(list.take(heard(2, 3, sdp(1, "0", "Studio Mic 3"))));
    CHECK(list.take(heard(3, 4, sdp(4, "4"))));
    CHECK(list.take(heard(4, 5, sdp(1, "0", "Studio Mic 2"), "198.51.100.9")));
    CHECK_FALSE(list.take(heard(5, 2, sdp(1, "0", "Studio Mic 2"))));
    // The one of its place and host that was heard last.
    const auto told = list.withdraw(heard(10, 1, ""));
    REQUIRE(told.size() == 1);
    CHECK_FALSE(told[0].isDeletion);
    CHECK_FALSE(told[0].isRepeat);
    CHECK(told[0].sessionDescription == sdp(1, "0", "Studio Mic 2"));
    CHECK(told[0].lastSeen == kBegun + std::chrono::seconds(5));
    // The second copy says nothing.
    CHECK(list.withdraw(heard(10, 1, "")).empty());
    // With no more of its entry, only that it ended, though another is called
    // the same.
    CHECK(list.take(heard(11, 6, sdp(6, "6"))));
    const auto ended = list.withdraw(heard(12, 4, ""));
    REQUIRE(ended.size() == 1);
    CHECK(ended[0].isDeletion);
    CHECK(ended[0].sessionDescription == sdp(4, "4"));
}

TEST_CASE("Without a hash, two sessions of one name are told apart by their o= lines") {
    SAPSessionList list;
    for (int second = 0; second < 600; second += 30) {
        CAPTURE(second);
        CHECK(list.take(heard(second, 0, sdp(1, "1"))) == (second == 0));
        CHECK(list.take(heard(second + 15, 0, sdp(9, "2"))) == (second == 0));
        CHECK(list.current(kBegun + std::chrono::seconds(second + 15)).size() == 2);
    }
    // One that says something else is still the same one.
    CHECK(list.take(heard(601, 0, sdp(5, "1"))));
    CHECK(list.current(kBegun + std::chrono::seconds(601)).size() == 2);
}

TEST_CASE("A sender that chose a new id, and one that goes back to the old one, are followed") {
    SAPSessionList list;
    const auto takeOld = [&](int second) { return list.take(heard(second, 1, sdp(1, "1"))); };
    const auto takeNew = [&](int second) { return list.take(heard(second, 2, sdp(9, "2"))); };
    const auto howMany = [&](int second) {
        return list.current(kBegun + std::chrono::seconds(second)).size();
    };
    CHECK(takeOld(0));
    for (const int second : {30, 60, 90, 120}) CHECK_FALSE(takeOld(second));
    CHECK(takeNew(180));
    CHECK_FALSE(takeNew(210));
    CHECK_FALSE(takeNew(240));
    CHECK(howMany(240) == 2);
    // The host has been silent about the old one for four intervals: whoever
    // went by it is told of the new one again, once.
    CHECK(takeNew(270));
    CHECK(howMany(270) == 1);
    CHECK_FALSE(takeNew(300));

    SUBCASE("back to the old one: both are there until the new one is given up") {
        CHECK(takeOld(330));
        CHECK(howMany(330) == 2);
        CHECK_FALSE(takeOld(360));
        CHECK_FALSE(takeOld(390));
        CHECK(takeOld(420));
        CHECK(howMany(420) == 1);
        CHECK_FALSE(takeOld(450));
    }
    SUBCASE("back to the old one at once, when the new one is withdrawn") {
        list.withdraw(heard(310, 2, ""));
        CHECK(howMany(310) == 0);
        CHECK(takeOld(330));
        CHECK_FALSE(takeOld(360));
    }
    SUBCASE("a change of the old one is news at once, and so is undoing it") {
        CHECK(list.take(heard(330, 3, sdp(5, "1"))));
        CHECK(takeOld(360));
        CHECK_FALSE(takeOld(390));
        CHECK(howMany(390) == 2);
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
        // Of one name, the first was taken to have changed.
        const bool isBack = time == 30 && second == sdp(9, "0");
        CHECK(list.take(heard(time, 1, sdp(1, "0"))) == isBack);
        CHECK_FALSE(list.take(heard(time + 1, 2, second)));
        CHECK(list.current(kBegun + std::chrono::seconds(time + 1)).size() == 2);
    }
}

TEST_CASE("With no session id, a new name that is withdrawn is followed back") {
    for (const std::string id : {"0", ""}) {
        CAPTURE(id);
        SAPSessionList list;
        CHECK(list.take(heard(0, 1, sdp(1, id))));
        CHECK(list.take(heard(30, 2, sdp(1, id, "Studio Mic 2"))));
        // One entry of the directory, which shows the first name again.
        const auto told = list.withdraw(heard(40, 2, ""));
        REQUIRE(told.size() == 1);
        CHECK_FALSE(told[0].isDeletion);
        CHECK(told[0].sessionDescription == sdp(1, id));
        CHECK_FALSE(list.take(heard(60, 1, sdp(1, id))));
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
        // Which goes on under the other name when one is withdrawn.
        for (const uint8_t hash : {uint8_t{1}, uint8_t{2}}) {
            CAPTURE(hash);
            SAPSessionList one = list;
            const auto told = one.withdraw(goodbye(hash, ""));
            REQUIRE(told.size() == 1);
            CHECK_FALSE(told.front().isDeletion);
            CHECK(told.front().sessionDescription == (hash == 1 ? mic2 : mic1));
            CHECK(left(one) == 1);
        }
    }
    SUBCASE("a second copy, of a sender that began its versions again") {
        CHECK(list.take(heard(0, 1, version(100, 1))));
        CHECK(list.take(heard(30, 2, version(5, 9))));
        for (int copy = 0; copy < 3; ++copy) {
            CHECK(list.withdraw(goodbye(1, "o=- 7 100 IN IP4 192.168.1.50\r\n")).empty());
            CHECK(left(list) == 1);
        }
    }
    SUBCASE("a second copy, of a sender that went back to the version before") {
        CHECK(list.take(heard(0, 1, version(1, 1))));
        CHECK(list.take(heard(10, 2, version(2, 9))));
        CHECK(list.take(heard(20, 1, version(1, 1))));
        for (int copy = 0; copy < 3; ++copy) {
            CHECK(list.withdraw(goodbye(2, line2)).empty());
            CHECK(left(list) == 1);
        }
        // Announced since, it can be withdrawn again.
        CHECK(list.take(heard(70, 2, version(2, 9))));
        SAPAnnouncement again = goodbye(2, line2);
        again.lastSeen = kBegun + std::chrono::seconds(80);
        CHECK(list.withdraw(again).size() == 1);
        CHECK(left(list) == 0);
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
    SUBCASE("more live ones than one host may have, and the rest made up by four") {
        const auto stream = [](int i) {
            return sdp(1, std::to_string(i + 1), "Stream " + std::to_string(i));
        };
        constexpr int kLive = 300;
        for (int i = 0; i < 2 * kLive; ++i) {
            list.take(heard(i / kLive, 0, stream(i % kLive), "192.168.1.60"));
        }
        for (int i = 0; i < kFull; ++i) {
            const std::string from = "198.51.100." + std::to_string(i % 4);
            list.take(heard(2, 0, stream(1000 + i), from));
        }
        const auto all = list.current(kBegun + std::chrono::seconds(2));
        CHECK(all.size() == SAPSessionList::kMost);
        CHECK(std::count_if(all.begin(), all.end(), [](const SAPAnnouncement& one) {
                  return one.sourceAddress == "192.168.1.60";
              }) == kLive);
    }
    SUBCASE("two hosts with as many each: always the same one loses") {
        for (const bool isFirst : {true, false}) {
            list = {};
            for (int i = 0; i < 2 * kFull; ++i) {
                const int which = i % kFull;
                const bool isA = (which % 2 == 0) == isFirst;
                list.take(heard(i / kFull, 0,
                                sdp(1, std::to_string(which + 1), "S " + std::to_string(which)),
                                isA ? "198.51.100.1" : "198.51.100.2"));
            }
            list.take(from(kNew, sdp(1), 1, 2));
            const auto all = list.current(kBegun + std::chrono::seconds(2));
            CHECK(std::count_if(all.begin(), all.end(), [](const SAPAnnouncement& one) {
                      return one.sourceAddress == "198.51.100.1";
                  }) == kFull / 2 - 1);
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
