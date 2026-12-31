//
// TestDescriptionSource.cpp
// AES67 Linux audio
//
// What a receiver takes for its description, and when it takes another one.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "DescriptionSource.h"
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

SDPSession announcedAs(const std::string& name, const std::string& group,
                       const std::string& origin = "192.0.2.1") {
    SDPSession made;
    made.sessionName = name;
    made.sessionID = 77;
    made.originAddress = origin;
    made.connectionAddress = group;
    return made;
}

/// These sessions, each heard from the host it names as its origin.
std::vector<SAPAnnouncement> heard(const std::vector<SDPSession>& sessions) {
    std::vector<SAPAnnouncement> made;
    for (const SDPSession& session : sessions) {
        SAPAnnouncement one;
        std::string& text = one.sessionDescription;
        text = SDPParser::generate(session);
        if (session.sessionID == 0) {
            // The writer chooses an id for a session that has none.
            const size_t at = text.find(' ', text.find("o=")) + 1;
            text.replace(at, text.find(' ', at) - at, "0");
        }
        one.sourceAddress = session.originAddress;
        made.push_back(std::move(one));
    }
    return made;
}

}  // namespace

TEST_CASE("A session is waited for by its name, and followed where it goes") {
    std::vector<SDPSession> announced{announcedAs("Other", "239.1.1.1")};
    SessionBook book("127.0.0.1");
    book.read(heard(announced));
    DescriptionSource source(DescribedBy::Session, "Studio A", &book);
    std::optional<SDPSession> inUse;
    CHECK_FALSE(source.poll(inUse, false, kNow));
    CHECK(source.note().find("Studio A") != std::string::npos);

    announced.push_back(announcedAs("Studio A", "239.1.1.2"));
    book.read(heard(announced));
    inUse = source.poll(inUse, false, kNow);
    REQUIRE(inUse);
    CHECK(inUse->connectionAddress == "239.1.1.2");
    CHECK(source.note().empty());
    CHECK_FALSE(source.poll(inUse, true, kNow));

    // A changed description is another announcement: the listener keeps the old
    // one beside it until that has not been repeated for an hour or more.
    announced.push_back(announcedAs("Studio A", "239.1.1.3"));
    announced.back().sessionVersion = announced[1].sessionVersion + 1;
    book.read(heard(announced));
    const auto moved = source.poll(inUse, true, kNow);
    REQUIRE(moved);
    CHECK(moved->connectionAddress == "239.1.1.3");
    CHECK_FALSE(source.poll(moved, true, kNow));

    // The same for a receiver that starts while both are listed.
    const auto fresh = source.poll(std::nullopt, false, kNow);
    REQUIRE(fresh);
    CHECK(fresh->connectionAddress == "239.1.1.3");

    // A device that begins its versions again is followed once its old
    // announcement is gone.
    book.read(heard({announcedAs("Studio A", "239.1.1.4")}));
    const auto again = source.poll(moved, true, kNow);
    REQUIRE(again);
    CHECK(again->connectionAddress == "239.1.1.4");
}

TEST_CASE("A description repeated while the newer one is silent is the one that counts") {
    // 90 s of silence: three announcements at the usual 30 s.
    SDPSession old = announcedAs("Studio A", "239.1.1.2");
    SDPSession newer = announcedAs("Studio A", "239.1.1.3");
    newer.sessionVersion = 900;
    std::vector<SAPAnnouncement> list = heard({old, newer});
    SessionBook book("127.0.0.1");
    const auto listedAt = [&](int oldSeen, int newerSeen) {
        list[0].lastSeen = kNow + std::chrono::seconds(oldSeen);
        list[1].lastSeen = kNow + std::chrono::seconds(newerSeen);
        book.read(list);
        REQUIRE(book.sessions().size() == 1);
        return book.sessions()[0].connectionAddress;
    };
    CHECK(listedAt(0, 30) == "239.1.1.3");
    // Not yet silent for long enough.
    CHECK(listedAt(120, 30) == "239.1.1.3");
    CHECK(listedAt(121, 30) == "239.1.1.2");
    // And back, when the newer one is announced again.
    CHECK(listedAt(121, 150) == "239.1.1.3");
}

TEST_CASE("Of one session the newest version is listed, and all of two") {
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
    SUBCASE("two whose sender chose no id") {
        first.sessionID = second.sessionID = 0;
        second.sessionName = "Studio B";
    }
    SUBCASE("one whose sender chose no id") {
        first.sessionID = second.sessionID = 0;
        listed = 1;
    }
    SUBCASE("two descriptions of one version") { second.sessionVersion = first.sessionVersion; }
    SessionBook book("127.0.0.1");
    for (const auto& order : {std::vector<SDPSession>{first, second}, {second, first}}) {
        book.read(heard(order));
        REQUIRE(book.sessions().size() == listed);
        if (listed == 1) CHECK(book.sessions()[0].connectionAddress == "239.1.1.3");
    }
}

TEST_CASE("A stranger with the same name is not followed, and is told of") {
    SessionBook book("127.0.0.1");
    book.read(heard({announcedAs("Studio A", "239.1.1.2")}));
    DescriptionSource source(DescribedBy::Session, "Studio A", &book);
    const std::optional<SDPSession> inUse = source.poll(std::nullopt, false, kNow);
    REQUIRE(inUse);
    book.read(heard({announcedAs("Studio A", "239.6.6.6", "198.51.100.9")}));
    CHECK_FALSE(source.poll(inUse, true, kNow));
    CHECK(source.note().find("198.51.100.9") != std::string::npos);
    // An announcement that is over leaves what is received as it is.
    book.read({});
    CHECK_FALSE(source.poll(inUse, true, kNow));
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
    CHECK_FALSE(source.poll(std::nullopt, false, kNow));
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
    const auto poll = [&] { got = source.poll(std::nullopt, false, now); };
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
    CHECK_FALSE(within(0.3, [&] { got = source.poll(inUse, false, now); },
                       [&] { return got.has_value(); }));
    std::remove(path);
}
