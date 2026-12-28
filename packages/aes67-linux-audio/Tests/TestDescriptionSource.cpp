//
// TestDescriptionSource.cpp
// AES67 Linux audio
//
// What a receiver takes for its description, and when it takes another one.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "DescriptionSource.h"
#include "NetworkEngine/Discovery/SAPSessionList.h"
#include "SessionBook.h"
#include "support/FakeParts.h"

#include <unistd.h>

#include <cstdio>
#include <fstream>

using namespace AES67;
using namespace AES67::LinuxAudio;
using namespace AES67::LinuxAudio::Test;

namespace {

const auto kNow = std::chrono::steady_clock::time_point{} + std::chrono::hours(1);
const SinkAudio kHeard{SinkAudio::State::Arriving, {}};

SinkAudio silentSince(int second) {
    return {SinkAudio::State::Silent, kNow + std::chrono::seconds(second)};
}

std::optional<std::string> playsAll(const SDPSession&) { return std::nullopt; }
std::optional<std::string> playsStereo(const SDPSession& session) {
    if (session.numChannels == 2) return std::nullopt;
    return "it has " + std::to_string(session.numChannels) + " channels";
}

SDPSession announcedAs(const std::string& name, const std::string& group,
                       const std::string& origin = "192.0.2.1") {
    SDPSession made;
    made.sessionName = name;
    made.sessionID = 77;
    made.originAddress = origin;
    made.connectionAddress = group;
    return made;
}

/// A session as it is heard from the host it names as its origin. A sender
/// changes the hash with the description.
SAPAnnouncement announcementOf(const SDPSession& session, uint16_t hash, int second = 0) {
    SAPAnnouncement one;
    std::string& text = one.sessionDescription;
    text = SDPParser::generate(session);
    if (session.sessionID == 0) {
        // The writer chooses an id for a session that has none.
        const size_t at = text.find(' ', text.find("o=")) + 1;
        text.replace(at, text.find(' ', at) - at, "0");
    }
    one.sourceAddress = session.originAddress;
    one.sessionName = session.sessionName;
    one.origin = SessionDirectory::originOf(text);
    one.msgIdHash = hash;
    one.lastSeen = kNow + std::chrono::seconds(second);
    return one;
}

/// What the listener has after these, heard one after the other.
std::vector<SAPAnnouncement> heard(const std::vector<SDPSession>& sessions) {
    SAPSessionList list;
    uint16_t hash = 0;
    for (const SDPSession& session : sessions) list.take(announcementOf(session, ++hash));
    return list.current(kNow);
}

}  // namespace

TEST_CASE("A session is waited for by its name, and followed where it goes") {
    std::vector<SDPSession> announced{announcedAs("Other", "239.1.1.1")};
    SessionBook book("127.0.0.1");
    book.read(heard(announced));
    DescriptionSource source(DescribedBy::Session, "Studio A", &book);
    std::optional<SDPSession> inUse;
    CHECK_FALSE(source.poll(inUse, {}, kNow, playsAll));
    CHECK(source.note().find("Studio A") != std::string::npos);

    announced.push_back(announcedAs("Studio A", "239.1.1.2"));
    book.read(heard(announced));
    inUse = source.poll(inUse, {}, kNow, playsAll);
    REQUIRE(inUse);
    CHECK(inUse->connectionAddress == "239.1.1.2");
    CHECK(source.note().empty());
    CHECK_FALSE(source.poll(inUse, kHeard, kNow, playsAll));

    // A changed description is another announcement: the listener keeps the old
    // one beside it until that has not been repeated for an hour or more.
    announced.push_back(announcedAs("Studio A", "239.1.1.3"));
    announced.back().sessionVersion = announced[1].sessionVersion + 1;
    book.read(heard(announced));
    const auto moved = source.poll(inUse, kHeard, kNow, playsAll);
    REQUIRE(moved);
    CHECK(moved->connectionAddress == "239.1.1.3");
    CHECK_FALSE(source.poll(moved, kHeard, kNow, playsAll));

    // The same for a receiver that starts while both are listed.
    const auto fresh = source.poll(std::nullopt, {}, kNow, playsAll);
    REQUIRE(fresh);
    CHECK(fresh->connectionAddress == "239.1.1.3");

    // A device that begins its versions again is followed at once.
    announced.push_back(announcedAs("Studio A", "239.1.1.4"));
    book.read(heard(announced));
    const auto again = source.poll(moved, kHeard, kNow, playsAll);
    REQUIRE(again);
    CHECK(again->connectionAddress == "239.1.1.4");
}

TEST_CASE("Of one session what its host said last is listed, and all of two") {
    SDPSession first = announcedAs("Studio A", "239.1.1.2");
    SDPSession second = announcedAs("Studio A", "239.1.1.3");
    second.sessionVersion = 900;
    size_t listed = 2;
    SUBCASE("one session") { listed = 1; }
    SUBCASE("one session, with another name now") {
        second.sessionName = "Studio B";
        listed = 1;
    }
    SUBCASE("two of one host, told apart by their ids") { second.sessionID = 78; }
    SUBCASE("two of one host, told apart by their users") { second.originUsername = "other"; }
    SUBCASE("two hosts") { second.originAddress = "192.0.2.2"; }
    SUBCASE("two of one o= line, told apart by their names") {
        second.sessionVersion = first.sessionVersion;
        second.sessionName = "Studio B";
    }
    SUBCASE("two whose sender chose no id") {
        first.sessionID = second.sessionID = 0;
        second.sessionName = "Studio B";
    }
    SUBCASE("one whose sender chose no id") {
        first.sessionID = second.sessionID = 0;
        listed = 1;
    }
    SUBCASE("two descriptions of one version, from a sender that counts none") {
        second.sessionVersion = first.sessionVersion;
        listed = 1;
    }
    SessionBook book("127.0.0.1");
    for (const auto& order : {std::vector<SDPSession>{first, second}, {second, first}}) {
        book.read(heard(order));
        REQUIRE(book.sessions().size() == listed);
        if (listed == 1) {
            CHECK(book.sessions()[0].connectionAddress == order.back().connectionAddress);
        }
    }
}

TEST_CASE("A session its host is silent about gives way to another of its name") {
    // RFC 2974 sec 4 keeps it for an hour. Three of its own intervals are what a
    // receiver waits, and which they are is in TestSAPSessionList. That a gap in
    // reception ends nothing is in TestSinkRepoint, by the same list.
    SDPSession gone = announcedAs("Studio A", "239.1.1.2");
    SDPSession now = announcedAs("Studio A", "239.1.1.3");
    now.sessionID = 78;  // chosen anew after a restart
    SAPSessionList list;
    SessionBook book("127.0.0.1");
    const auto announce = [&](const SDPSession& session, uint16_t hash, int second) {
        const SAPAnnouncement one = announcementOf(session, hash, second);
        list.take(one);
        book.read(list.current(one.lastSeen));
    };
    for (int second = -120; second <= 0; second += 30) announce(gone, 1, second);
    DescriptionSource source(DescribedBy::Session, "Studio A", &book);
    const std::optional<SDPSession> inUse = source.poll(std::nullopt, {}, kNow, playsAll);
    REQUIRE(inUse);

    SUBCASE("of the same host, and back when that one is given up") {
        for (const int second : {30, 60, 90}) {
            announce(now, 2, second);
            CHECK_FALSE(source.poll(inUse, {}, kNow, playsAll));
        }
        announce(now, 2, 120);
        const auto moved = source.poll(inUse, {}, kNow, playsAll);
        REQUIRE(moved);
        CHECK(moved->connectionAddress == "239.1.1.3");
        const auto fresh = source.poll(std::nullopt, {}, kNow, playsAll);
        REQUIRE(fresh);
        CHECK(fresh->connectionAddress == "239.1.1.3");

        announce(now, 2, 150);
        for (const int second : {180, 210, 240}) {
            announce(gone, 1, second);
            CHECK(book.sessions().size() == 2);  // it is there again
            CHECK_FALSE(source.poll(moved, {}, kNow, playsAll));
        }
        announce(gone, 1, 270);
        const auto back = source.poll(moved, {}, kNow, playsAll);
        REQUIRE(back);
        CHECK(back->connectionAddress == "239.1.1.2");
        CHECK_FALSE(source.poll(back, {}, kNow, playsAll));
    }
    SUBCASE("and not while both are announced") {
        for (const int period : {30, 300}) {
            CAPTURE(period);
            list = {};
            announce(gone, 1, 0);
            for (int second = 0; second < 10 * period; second += period) {
                announce(now, 2, second + period / 2);
                REQUIRE(book.sessions().size() == 2);
                CHECK_FALSE(source.poll(inUse, {}, kNow, playsAll));
                announce(gone, 1, second + period);
                REQUIRE(book.sessions().size() == 2);
                CHECK_FALSE(source.poll(inUse, {}, kNow, playsAll));
            }
        }
    }
    SUBCASE("and not to one of another name, nor of another host") {
        SDPSession other = now;
        other.sessionName = "Studio B";
        now.originAddress = "192.0.2.2";
        for (int second = 30; second <= 300; second += 30) {
            announce(other, 2, second);
            announce(now, 3, second);
        }
        CHECK(book.sessions().size() == 3);
    }
    SUBCASE("but one that changed is followed, and not another of its name") {
        announce(now, 2, 10);
        SDPSession changed = gone;
        changed.connectionAddress = "239.1.1.4";
        ++changed.sessionVersion;
        // Whatever the order they are listed in: withdrawn and announced again,
        // the other one comes last.
        for (const bool isLast : {false, true}) {
            CAPTURE(isLast);
            announce(gone, 1, 20);
            announce(changed, 3, 20);
            if (isLast) {
                SAPAnnouncement goodbye = announcementOf(now, 2, 20);
                goodbye.isDeletion = true;
                list.withdraw(goodbye);
                announce(now, 2, 21);
            }
            REQUIRE(book.sessions().size() == 2);
            const auto moved = source.poll(inUse, kHeard, kNow, playsAll);
            REQUIRE(moved);
            CHECK(moved->connectionAddress == "239.1.1.4");
        }
    }
    SUBCASE("which its sender may go back to, having chosen no id") {
        list = {};
        gone.sessionID = now.sessionID = 0;
        announce(gone, 1, -30);
        announce(gone, 1, 0);
        const auto first = source.poll(std::nullopt, {}, kNow, playsAll);
        REQUIRE(first);
        for (int second = 30; second <= 150; second += 30) {
            announce(now, 2, second);
            REQUIRE(book.sessions().size() == 1);  // the same one, changed
            CHECK(book.sessions()[0].connectionAddress == "239.1.1.3");
        }
        // The same one or another: while its packets arrive it is another.
        CHECK_FALSE(source.poll(first, kHeard, kNow, playsAll));
        const auto moved = source.poll(first, silentSince(140),
                                       kNow + std::chrono::seconds(156), playsAll);
        REQUIRE(moved);
        for (int second = 180; second <= 240; second += 30) {
            announce(gone, 1, second);
            CHECK(book.sessions().size() == 2);  // or two, for all it knows
            CHECK_FALSE(source.poll(moved, kHeard, kNow, playsAll));
        }
        announce(gone, 1, 270);
        REQUIRE(book.sessions().size() == 1);
        CHECK(book.sessions()[0].connectionAddress == "239.1.1.2");
    }
    SUBCASE("at once, when it is withdrawn") {
        announce(now, 2, 10);
        CHECK_FALSE(source.poll(inUse, kHeard, kNow, playsAll));
        SAPAnnouncement goodbye = announcementOf(gone, 1, 11);
        goodbye.isDeletion = true;
        list.withdraw(goodbye);
        book.read(list.current(goodbye.lastSeen));
        // Unless it goes on being heard.
        CHECK_FALSE(source.poll(inUse, kHeard, kNow, playsAll));
        const auto moved = source.poll(inUse, {}, kNow, playsAll);
        REQUIRE(moved);
        CHECK(moved->connectionAddress == "239.1.1.3");
    }
    SUBCASE("when its packets have stopped") {
        const auto at = [](int second) { return kNow + std::chrono::seconds(second); };
        CHECK_FALSE(source.poll(inUse, silentSince(5), at(9), playsAll));
        announce(now, 2, 10);
        CHECK_FALSE(source.poll(inUse, kHeard, at(10), playsAll));
        CHECK_FALSE(source.poll(inUse, silentSince(5), at(15), playsAll));
        const auto moved = source.poll(inUse, silentSince(5), at(16), playsAll);
        REQUIRE(moved);
        CHECK(moved->connectionAddress == "239.1.1.3");
        // And not back, though nothing comes from there and both are announced.
        announce(gone, 1, 30);
        announce(now, 2, 31);
        CHECK_FALSE(source.poll(moved, silentSince(16), at(200), playsAll));
    }
    SUBCASE("which, once withdrawn, leaves nothing until the old one is heard again") {
        // The old one was left without a deletion: its group may be silent.
        list = {};
        gone.sessionID = now.sessionID = 0;
        announce(gone, 1, 0);
        announce(now, 2, 30);
        SAPAnnouncement goodbye = announcementOf(now, 2, 40);
        goodbye.isDeletion = true;
        list.withdraw(goodbye);
        book.read(list.current(goodbye.lastSeen));
        CHECK(book.sessions().empty());
        announce(gone, 1, 60);
        REQUIRE(book.sessions().size() == 1);
        CHECK(book.sessions()[0].connectionAddress == "239.1.1.2");
    }
}

TEST_CASE("Of the sessions of its name a receiver takes the first it can play, or stays") {
    const auto at = [](int second) { return kNow + std::chrono::seconds(second); };
    SDPSession stereo = announcedAs("Studio A", "239.1.1.2");
    SDPSession mono = announcedAs("Studio A", "239.1.1.3");
    mono.sessionID = 78;
    mono.numChannels = 1;
    SDPSession other = announcedAs("Studio A", "239.1.1.4");
    other.sessionID = 79;
    SessionBook book("127.0.0.1");
    const auto read = [&](const std::vector<SAPAnnouncement>& all) { book.read(all); };
    DescriptionSource source(DescribedBy::Session, "Studio A", &book);

    // With nothing in use, whatever the order they are listed in.
    read({announcementOf(mono, 2, 0), announcementOf(stereo, 1, 0)});
    std::optional<SDPSession> inUse = source.poll(std::nullopt, {}, kNow, playsStereo);
    REQUIRE(inUse);
    CHECK(inUse->connectionAddress == "239.1.1.2");

    SUBCASE("it stays when the only other one is not to be played") {
        read({announcementOf(stereo, 1, 0), announcementOf(mono, 2, 12)});
        for (int second = 18; second < 100; ++second) {
            CHECK_FALSE(source.poll(inUse, silentSince(10), at(second), playsStereo));
        }
        CHECK(source.note() == "\"Studio A\" at 239.1.1.3:5004 is not followed: it has 1 channels");
    }
    SUBCASE("it goes to the next one") {
        read({announcementOf(stereo, 1, 0), announcementOf(mono, 2, 13),
              announcementOf(other, 3, 12)});
        inUse = source.poll(inUse, silentSince(10), at(18), playsStereo);
        REQUIRE(inUse);
        CHECK(inUse->connectionAddress == "239.1.1.4");
    }
    SUBCASE("it does not follow its own session to what is not to be played") {
        SDPSession changed = stereo;
        changed.numChannels = 1;
        read({announcementOf(changed, 4, 12)});
        CHECK_FALSE(source.poll(inUse, kHeard, at(12), playsStereo));
        CHECK_FALSE(source.note().empty());
    }
    SUBCASE("one that had to take what it cannot play leaves it for what it can") {
        DescriptionSource late(DescribedBy::Session, "Studio A", &book);
        read({announcementOf(mono, 2, 0)});
        inUse = late.poll(std::nullopt, {}, kNow, playsStereo);
        REQUIRE(inUse);
        CHECK(inUse->numChannels == 1);
        CHECK_FALSE(late.poll(inUse, {}, at(1), playsStereo));
        SDPSession strangers = stereo;
        strangers.originAddress = "198.51.100.9";
        read({announcementOf(mono, 2, 0), announcementOf(strangers, 5, 1)});
        CHECK_FALSE(late.poll(inUse, {}, at(2), playsStereo));
        read({announcementOf(mono, 2, 0), announcementOf(stereo, 1, 2)});
        inUse = late.poll(inUse, {}, at(2), playsStereo);
        REQUIRE(inUse);
        CHECK(inUse->connectionAddress == "239.1.1.2");
    }
}

TEST_CASE("A stranger with the same name is not followed, and is told of") {
    SessionBook book("127.0.0.1");
    book.read(heard({announcedAs("Studio A", "239.1.1.2")}));
    DescriptionSource source(DescribedBy::Session, "Studio A", &book);
    const std::optional<SDPSession> inUse = source.poll(std::nullopt, {}, kNow, playsAll);
    REQUIRE(inUse);
    book.read(heard({announcedAs("Studio A", "239.6.6.6", "198.51.100.9")}));
    CHECK_FALSE(source.poll(inUse, kHeard, kNow, playsAll));
    CHECK(source.note().find("198.51.100.9") != std::string::npos);
    // An announcement that is over leaves what is received as it is.
    book.read({});
    CHECK_FALSE(source.poll(inUse, kHeard, kNow, playsAll));
}

TEST_CASE("An announcement counts only from the host it names as its origin") {
    SAPAnnouncement real;
    real.sessionDescription = SDPParser::generate(announcedAs("Studio A", "239.1.1.2"));
    real.sourceAddress = "192.0.2.1";
    SessionBook book("127.0.0.1");
    book.read({real});
    REQUIRE(book.sessions().size() == 1);
    CHECK(book.sessions()[0].sessionName == "Studio A");

    // Somebody else, with the name and the origin of the real one and a higher
    // version, and with the very same text.
    SDPSession borrowed = announcedAs("Studio A", "239.6.6.6");
    borrowed.sessionVersion = 9;
    SAPAnnouncement forged;
    forged.sessionDescription = SDPParser::generate(borrowed);
    forged.sourceAddress = "198.51.100.9";
    SAPAnnouncement repeated = real;
    repeated.sourceAddress = "198.51.100.9";
    book.read({repeated, forged, real});
    REQUIRE(book.sessions().size() == 1);
    CHECK(book.sessions()[0].connectionAddress == "239.1.1.2");
    book.read({repeated, forged});
    CHECK(book.sessions().empty());

    // And whoever waits for it is told, rather than that nobody announces it.
    DescriptionSource source(DescribedBy::Session, "Studio A", &book);
    CHECK_FALSE(source.poll(std::nullopt, {}, kNow, playsAll));
    CHECK(source.note() == "\"Studio A\" is announced by 198.51.100.9 and names 192.0.2.1 as its "
                           "origin: only that host's own announcement counts");
    CHECK(book.whyMissing("Studio B") == "no session \"Studio B\" announced yet");
    book.read({});
    CHECK(book.whyMissing("Studio A") == "no session \"Studio A\" announced yet");
}

TEST_CASE("A session whose description cannot be used is told of with the reason") {
    // No a=rtpmap line, so nothing says what its samples are.
    std::vector<SAPAnnouncement> odd = heard({announcedAs("Studio A", "239.1.1.2")});
    std::string& text = odd[0].sessionDescription;
    const size_t map = text.find("a=rtpmap");
    REQUIRE(map != std::string::npos);
    text.erase(map, text.find('\n', map) - map + 1);
    odd[0].sessionName = "Studio A";
    std::string reason;
    REQUIRE_FALSE(SDPParser::parseString(text, &reason));
    REQUIRE_FALSE(reason.empty());

    SessionBook book("127.0.0.1");
    for (int time = 0; time < 2; ++time) {  // read, and then remembered
        book.read(odd);
        CHECK(book.sessions().empty());
        CHECK(book.whyMissing("Studio A") == "\"Studio A\" cannot be used: " + reason);
    }
}

TEST_CASE("A file is read, read again while nothing arrives, and refused with the reason") {
    char path[] = "/tmp/aes67-description-XXXXXX";
    const int fd = ::mkstemp(path);
    REQUIRE(fd >= 0);
    ::close(fd);
    const auto write = [&](const std::string& text) { std::ofstream(path) << text; };

    DescriptionSource source(DescribedBy::File, path, nullptr);
    std::optional<SDPSession> got;
    auto now = kNow;
    const auto poll = [&] { got = source.poll(std::nullopt, {}, now, playsAll); };
    write("not a description\n");
    CHECK(within(5.0, poll, [&] { return !source.note().empty(); }));
    CHECK_FALSE(got);

    write(SDPParser::generate(announcedAs("From a file", "239.1.1.4")));
    // Not before its time.
    for (int i = 0; i < 5; ++i) poll();
    CHECK_FALSE(got);
    now += DescriptionSource::kRetryEvery;
    REQUIRE(within(5.0, poll, [&] { return got.has_value(); }));
    CHECK(got->connectionAddress == "239.1.1.4");
    CHECK(source.note().empty());

    // The same again is no change, and a stream that is heard does not ask.
    const auto inUse = got;
    now += DescriptionSource::kRetryEvery;
    CHECK_FALSE(within(0.3, [&] { got = source.poll(inUse, {}, now, playsAll); },
                       [&] { return got.has_value(); }));
    std::remove(path);
}
