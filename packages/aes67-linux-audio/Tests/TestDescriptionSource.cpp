//
// TestDescriptionSource.cpp
// AES67 Linux audio
//
// What a receiver takes for its description, and when it takes another one.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "DescriptionSource.h"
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

}  // namespace

TEST_CASE("A session is waited for by its name, and followed where it goes") {
    std::vector<SDPSession> announced{announcedAs("Other", "239.1.1.1")};
    DescriptionSource source(DescribedBy::Session, "Studio A",
                             [&]() -> const std::vector<SDPSession>& { return announced; });
    std::optional<SDPSession> inUse;
    CHECK_FALSE(source.poll(inUse, false, kNow));
    CHECK(source.note().find("Studio A") != std::string::npos);

    announced.push_back(announcedAs("Studio A", "239.1.1.2"));
    inUse = source.poll(inUse, false, kNow);
    REQUIRE(inUse);
    CHECK(inUse->connectionAddress == "239.1.1.2");
    CHECK(source.note().empty());
    CHECK_FALSE(source.poll(inUse, true, kNow));

    announced[1].connectionAddress = "239.1.1.3";
    const auto moved = source.poll(inUse, true, kNow);
    REQUIRE(moved);
    CHECK(moved->connectionAddress == "239.1.1.3");
}

TEST_CASE("A stranger with the same name is not followed, and is told of") {
    std::vector<SDPSession> announced{announcedAs("Studio A", "239.1.1.2")};
    DescriptionSource source(DescribedBy::Session, "Studio A",
                             [&]() -> const std::vector<SDPSession>& { return announced; });
    const std::optional<SDPSession> inUse = source.poll(std::nullopt, false, kNow);
    REQUIRE(inUse);
    announced = {announcedAs("Studio A", "239.6.6.6", "198.51.100.9")};
    CHECK_FALSE(source.poll(inUse, true, kNow));
    CHECK(source.note().find("198.51.100.9") != std::string::npos);
    // An announcement that is over leaves what is received as it is.
    announced.clear();
    CHECK_FALSE(source.poll(inUse, true, kNow));
}

TEST_CASE("A file is read, read again while nothing arrives, and refused with the reason") {
    char path[] = "/tmp/aes67-description-XXXXXX";
    const int fd = ::mkstemp(path);
    REQUIRE(fd >= 0);
    ::close(fd);
    const auto write = [&](const std::string& text) { std::ofstream(path) << text; };

    DescriptionSource source(DescribedBy::File, path, {});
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
