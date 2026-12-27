//
// TestStatus.cpp
// AES67 Linux audio
//
// The status page, asked for over a socket as a program would, and the journal.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Ravenna/Json.h"
#include "StatusPage.h"
#include "StatusReport.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <string>

using namespace AES67::LinuxAudio;
using AES67::Ravenna::JsonValue;
using AES67::Ravenna::parseJson;

namespace {

ServiceStatus example() {
    ServiceStatus status;
    status.interfaceName = "eth0";
    status.address = "192.0.2.5";
    status.clock = {ClockState::Holdover, "00-1D-C1-FF-FE-12-34-56", -1250, "lost", 380};
    status.playback = CardStatus{true, {48000, 8, SampleFormat::S24In3, 256, 768}, 3, ""};
    StreamStatus stream;
    stream.name = "A \"quoted\" name";
    stream.state = "receiving";
    stream.address = "239.1.2.3:5004";
    stream.format = "L24/48000/2, 48 frames";
    stream.packets = 5000000000;
    stream.lost = 2;
    stream.driftPpm = -12.3456;
    stream.fill = 300;
    stream.target = 496;
    status.receivers.push_back(stream);
    return status;
}

/// The whole answer to one request, headers and all.
std::string ask(uint16_t port, const std::string& request) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    REQUIRE(::connect(fd, reinterpret_cast<sockaddr*>(&to), sizeof(to)) == 0);
    REQUIRE(::send(fd, request.data(), request.size(), 0) ==
            static_cast<ssize_t>(request.size()));
    std::string answer;
    char buffer[4096];
    for (ssize_t got = 0; (got = ::recv(fd, buffer, sizeof(buffer), 0)) > 0;) {
        answer.append(buffer, static_cast<size_t>(got));
    }
    ::close(fd);
    return answer;
}

}  // namespace

TEST_CASE("The status is JSON and has everything in it") {
    JsonValue json;
    std::string error;
    REQUIRE_MESSAGE(parseJson(statusJson(example()), json, error), error);
    CHECK(json["interface"].asString() == "eth0");
    CHECK(json["clock"]["state"].asString() == "holdover");
    CHECK(json["clock"]["grandmaster"].asString() == "00-1D-C1-FF-FE-12-34-56");
    CHECK(json["clock"]["offset_ns"].asNumber() == -1250);
    CHECK(json["clock"]["deviation_ns"].asNumber() == 380);
    CHECK(json["playback"]["state"].asString() == "running");
    CHECK(json["playback"]["format"].asString() == "S24_3LE");
    CHECK(json["playback"]["xruns"].asNumber() == 3);
    CHECK(json["capture"].isNull());
    REQUIRE(json["receivers"].asArray().size() == 1);
    const JsonValue& stream = json["receivers"].asArray()[0];
    CHECK(stream["name"].asString() == "A \"quoted\" name");
    CHECK(stream["packets"].asNumber() == 5000000000);
    CHECK(stream["lost"].asNumber() == 2);
    CHECK(stream["drift_ppm"].asNumber() == doctest::Approx(-12.35));
    CHECK(stream["ring_frames"].asNumber() == 300);
    CHECK(json["senders"].asArray().empty());
}

TEST_CASE("An offset of seconds or of decades is written out whole") {
    ServiceStatus status = example();
    status.clock.offsetNs = -37000012345;
    CHECK(statusJson(status).find("\"offset_ns\":-37000012345,") != std::string::npos);
    // A grandmaster that counts from zero. Past 2^53 a JSON number is a double,
    // which at 1.8e18 steps by 256 ns.
    status.clock.offsetNs = 1780000000123456768;
    CHECK(statusJson(status).find("\"offset_ns\":1780000000123456768,") != std::string::npos);
}

TEST_CASE("The page answers GET /status and nothing else") {
    StatusPage page;
    std::string error;
    REQUIRE_MESSAGE(page.start(0, error), error);
    page.show("{\"a\":1}\n");
    const std::string good = ask(page.port(), "GET /status HTTP/1.1\r\n\r\n");
    CHECK(good.rfind("HTTP/1.1 200", 0) == 0);
    CHECK(good.find("Content-Type: application/json") != std::string::npos);
    CHECK(good.find("{\"a\":1}") != std::string::npos);
    CHECK(ask(page.port(), "GET / HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 404", 0) == 0);
    CHECK(ask(page.port(), "PATCH /status HTTP/1.1\r\nContent-Length: 2\r\n\r\n{}")
              .rfind("HTTP/1.1 405", 0) == 0);
}

TEST_CASE("A page goes to the port it is given, also when it could not at first") {
    StatusPage other;
    std::string error;
    REQUIRE_MESSAGE(other.start(0, error), error);
    const uint16_t port = other.port();
    StatusPage page;
    CHECK_FALSE(page.goTo(port, error));
    CHECK(page.port() == 0);
    other.stop();
    REQUIRE_MESSAGE(page.goTo(port, error), error);
    CHECK(page.port() == port);
    CHECK(page.goTo(port, error));  // stays
    CHECK(ask(port, "GET / HTTP/1.1\r\n\r\n").rfind("HTTP/1.1 404", 0) == 0);
    CHECK(page.goTo(0, error));
    CHECK(page.port() == 0);
}

TEST_CASE("The journal has a line for what changed and none for what did not") {
    StatusLog log;
    ServiceStatus status = example();
    CHECK(log.changes(status).size() == 3);  // the clock, the card and the stream
    status.receivers[0].packets += 1000;
    status.receivers[0].driftPpm = 5.0;
    status.clock.offsetNs = 99;
    CHECK(log.changes(status).empty());
    status.receivers[0].state = "silent";
    const auto lines = log.changes(status);
    REQUIRE(lines.size() == 1);
    CHECK(lines[0] == "receiver \"A \"quoted\" name\" silent");
}
