//
// TestSettings.cpp
// AES67 Linux audio
//
// The configuration file: what a good one gives, and that a bad one is refused
// with the line or the key that is wrong. And the command line.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/PacketBudget.h"
#include "Options.h"
#include "SenderStream.h"
#include "Settings.h"

#include <iostream>
#include <sstream>
#include <string>
#include <vector>

using namespace AES67::LinuxAudio;

namespace {

/// A good file with one part of it changed.
std::string with(const std::string& from, const std::string& to) {
    std::string text = R"({
  "interface": "eth0",
  "clock": "ptp",
  "domain": 3,
  "status_port": 9080,
  "playback": {"device": "hw:0,0", "rate": 48000, "channels": 8, "period": 128},
  "capture": {"device": "hw:1,0", "channels": 4, "format": "S24_3LE"},
  "receivers": [
    {"session": "Studio A", "channels": {"1": 1, "2": 2}, "delay_ms": 5},
    {"name": "Hall", "url": "http://192.0.2.10/hall.sdp", "channels": {"7": 1, "8": 1}}
  ],
  "senders": [
    {"name": "Desk", "address": "239.1.2.3", "port": 5006, "encoding": "L16",
     "ptime_ms": 0.125, "channels": [3, 4]}
  ]
})";
    if (!from.empty()) {
        const auto at = text.find(from);
        REQUIRE(at != std::string::npos);
        text.replace(at, from.size(), to);
    }
    return text;
}

std::string refusal(const std::string& from, const std::string& to) {
    std::string error;
    CHECK_FALSE(parseSettings(with(from, to), error));
    return error;
}

/// Whether the refusal begins with the key and says something after it.
bool names(const std::string& refused, const std::string& key) {
    return refused.rfind(key + ": ", 0) == 0 && refused.size() > key.size() + 2;
}

}  // namespace

TEST_CASE("A good file gives what it says, and its defaults") {
    std::string error;
    const auto settings = parseSettings(with("", ""), error);
    REQUIRE_MESSAGE(settings, error);
    CHECK(settings->interfaceName == "eth0");
    CHECK(settings->clock.ptp);
    CHECK(settings->clock.domain == 3);
    CHECK(settings->clock.taiOffset == 37);
    CHECK(settings->statusPort == 9080);

    REQUIRE(settings->playback);
    CHECK(settings->playback->device == "hw:0,0");
    CHECK(settings->playback->channels == 8);
    CHECK(settings->playback->period == 128);
    // Three periods, but of those the card gives, which may be others.
    CHECK(settings->playback->buffer == 0);
    CHECK(settings->playback->bufferFor(256) == 768);
    CHECK_FALSE(settings->playback->format);
    REQUIRE(settings->capture);
    CHECK(settings->capture->rate == 48000);
    CHECK(settings->capture->format == SampleFormat::S24In3);

    REQUIRE(settings->receivers.size() == 2);
    CHECK(settings->receivers[0].name == "Studio A");
    CHECK(settings->receivers[0].describedBy == DescribedBy::Session);
    CHECK(settings->receivers[0].delayMs == 5);
    REQUIRE(settings->receivers[1].routes.size() == 2);
    CHECK(settings->receivers[1].describedBy == DescribedBy::Url);
    // One channel of the stream on two of the card's, counted from zero here.
    CHECK(settings->receivers[1].routes[0] == AES67::ChannelRoute{0, 6});
    CHECK(settings->receivers[1].routes[1] == AES67::ChannelRoute{0, 7});

    REQUIRE(settings->senders.size() == 1);
    CHECK(settings->senders[0].ptimeUs == 125);
    CHECK(settings->senders[0].channels == std::vector<size_t>{2, 3});
}

TEST_CASE("What is not JSON is refused with its line") {
    CHECK(refusal("\"domain\": 3,", "\"domain\": 3").find("line 5: ") == 0);
    // A second list of the same name would take the place of the first.
    const std::string twice = refusal("\"senders\"", "\"receivers\": [],\n  \"senders\"");
    CHECK(twice.find("line 12: ") == 0);
    CHECK(twice.find("\"receivers\"") != std::string::npos);
    std::string error;
    CHECK_FALSE(parseSettings("", error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(parseSettings("[1]", error));
    CHECK(names(error, "the file"));
}

TEST_CASE("What is wrong is refused with its key") {
    CHECK(names(refusal("\"eth0\"", "7"), "interface"));
    CHECK(names(refusal("\"interface\": \"eth0\",", ""), "interface"));
    CHECK(names(refusal("\"clock\": \"ptp\"", "\"clock\": \"gps\""), "clock"));
    CHECK(names(refusal("\"domain\": 3", "\"domain\": 128"), "domain"));
    CHECK(names(refusal("\"domain\": 3", "\"domain\": 1.5"), "domain"));
    CHECK(names(refusal("9080", "70000"), "status_port"));
    CHECK(names(refusal("\"status_port\"", "\"statusport\""), "statusport"));
    CHECK(names(refusal("\"rate\": 48000", "\"rate\": 32000"), "playback.rate"));
    CHECK(names(refusal("\"channels\": 8", "\"channels\": 0"), "playback.channels"));
    CHECK(names(refusal("\"period\": 128", "\"period\": 128, \"buffer\": 200"),
                "playback.buffer"));
    CHECK(names(refusal("S24_3LE", "S24"), "capture.format"));
    CHECK(names(refusal("\"port\": 5006", "\"port\": \"5006\""), "senders[0].port"));
    CHECK(names(refusal("239.1.2.3", "239.1.2"), "senders[0].address"));
    CHECK(names(refusal("\"L16\"", "\"AM824\""), "senders[0].encoding"));
    CHECK(names(refusal("0.125", "2"), "senders[0].ptime_ms"));
    CHECK(names(refusal("[3, 4]", "[3, 5]"), "senders[0].channels[1]"));
    CHECK(names(refusal("[3, 4]", "[]"), "senders[0].channels"));
    CHECK(names(refusal("\"delay_ms\": 5", "\"delay\": 5"), "receivers[0].delay"));
    CHECK(names(refusal("{\"1\": 1, \"2\": 2}", "{\"9\": 1}"), "receivers[0].channels.9"));
    CHECK(names(refusal("{\"1\": 1, \"2\": 2}", "{\"1\": 0}"), "receivers[0].channels.1"));
    CHECK(names(refusal("{\"1\": 1, \"2\": 2}", "[1, 2]"), "receivers[0].channels"));
    CHECK(names(refusal("http://", "https://"), "receivers[1].url"));
    CHECK(names(refusal("\"session\": \"Studio A\"", "\"session\": \"A\", \"sdp\": \"/a\""),
                "receivers[0]"));
    CHECK(names(refusal("\"session\": \"Studio A\"", "\"name\": \"A\""), "receivers[0]"));
}

TEST_CASE("What does not go together is refused too") {
    // Two streams on one of the card's channels are not a mix.
    CHECK(names(refusal("{\"7\": 1, \"8\": 1}", "{\"2\": 1}"), "receivers[1].channels"));
    CHECK(names(refusal("\"Hall\"", "\"Studio A\""), "receivers[1].name"));
    CHECK(names(refusal("\"playback\"", "\"playback_\""), "playback"));
    CHECK(names(refusal("\"clock\": \"ptp\"",
                        "\"clock\": \"ptp\", \"grandmaster\": \"00-1D-C1-FF-FE-12-34-56\""),
                "grandmaster"));
    // A line break in a name would write another line into the description.
    CHECK(names(refusal("\"Desk\"", "\"Desk\\r\\na=x\""), "senders[0].name"));
}

TEST_CASE("A stream of more than 8 channels is taken with a warning") {
    // AES67-2018 sec 7: receivers have to take 1 to 8.
    const std::string old = "\"channels\": 4, \"format\"";
    const std::string sixteen = "\"channels\": 16, \"format\"";
    const auto warningsFor = [&](const std::string& channels) {
        std::string text = with(old, sixteen);
        const std::string two = "\"channels\": [3, 4]";
        text.replace(text.find(two), two.size(), "\"channels\": " + channels);
        std::ostringstream said;
        std::streambuf* const before = std::cerr.rdbuf(said.rdbuf());
        std::string error;
        const bool isTaken = parseSettings(text, error).has_value();
        std::cerr.rdbuf(before);
        CHECK_MESSAGE(isTaken, error);
        return said.str();
    };
    CHECK(warningsFor("[1, 2, 3, 4, 5, 6, 7, 8]") == "");
    CHECK(warningsFor("[1, 2, 3, 4, 5, 6, 7, 8, 9]") ==
          "warning: senders[0].channels: 9 channels in one stream; an AES67 receiver only has to "
          "take up to 8\n");
}

TEST_CASE("A packet that does not fit in an Ethernet frame is refused") {
    // 1500 bytes less 40 of IP, UDP and RTP headers: 1460 bytes. At 48 kHz and
    // 4 ms a channel of L24 takes 576 of them, so two fit and three do not.
    const std::string two = R"("L24", "ptime_ms": 4, "channels": [1, 2]})";
    const std::string three = R"("L24", "ptime_ms": 4, "channels": [1, 2, 3]})";
    const std::string old = "\"L16\",\n     \"ptime_ms\": 0.125, \"channels\": [3, 4]}";
    std::string error;
    CHECK(parseSettings(with(old, two), error));
    CHECK(names(refusal(old, three), "senders[0].channels"));
}

TEST_CASE("At 44.1 kHz a packet has as many frames as at 48, and its real time is told") {
    // AES67-2018 sec 7.2.
    struct Row {
        const char* asked;
        uint32_t frames48;
        const char* told;
    };
    for (const Row& row : {Row{"0.125", 6, "a=ptime:0.136"}, Row{"0.25", 12, "a=ptime:0.272"},
                           Row{"0.333", 16, "a=ptime:0.363"}, Row{"1", 48, "a=ptime:1.088"},
                           Row{"4", 192, "a=ptime:4.354"}}) {
        INFO("ptime_ms ", row.asked);
        std::string error;
        const auto settings = parseSettings(
            with("0.125", std::string(row.asked) + ", \"rate\": 44100"), error);
        REQUIRE_MESSAGE(settings, error);
        const std::string text = AES67::SDPParser::generate(
            describeSender(settings->senders[0], "192.0.2.1", 0, "", 1));
        CHECK(text.find(std::string(row.told) + "\r\n") != std::string::npos);
        // What a receiver makes of it, from the packet time alone.
        const auto heard = AES67::SDPParser::parseString(text);
        REQUIRE(heard);
        CHECK(AES67::PacketBudget::framesPerPacket(44100, heard->ptimeUs, 0) == row.frames48);
    }
}

TEST_CASE("The grandmaster of a system clock is written the way SDP has it") {
    std::string error;
    const auto settings =
        parseSettings(with("\"clock\": \"ptp\"",
                           "\"clock\": \"system\", \"grandmaster\": \"00:1d:c1:ff:fe:12:34:56\""),
                      error);
    REQUIRE_MESSAGE(settings, error);
    CHECK(settings->clock.grandmaster == "00-1D-C1-FF-FE-12-34-56");
    CHECK(names(refusal("\"clock\": \"ptp\"",
                        "\"clock\": \"system\", \"grandmaster\": \"00:1d:c1:12:34:56\""),
                "grandmaster"));
}

TEST_CASE("A change of streams alone is told from any other") {
    std::string error;
    const auto one = parseSettings(with("", ""), error);
    const auto streams = parseSettings(with("\"delay_ms\": 5", "\"delay_ms\": 6"), error);
    const auto card = parseSettings(with("\"period\": 128", "\"period\": 256"), error);
    const auto page = parseSettings(with("9080", "9081"), error);
    REQUIRE((one && streams && card && page));
    CHECK(one->sameButForStreams(*streams));
    CHECK(one->sameButForStreams(*page));  // no audio depends on it
    CHECK_FALSE(one->sameButForStreams(*card));
}

TEST_CASE("The example that is shipped is a good one") {
    std::string error;
    const auto settings = readSettings(AES67_EXAMPLE_FILE, error);
    REQUIRE_MESSAGE(settings, error);
    CHECK_FALSE(settings->receivers.empty());
    CHECK_FALSE(settings->senders.empty());
    CHECK_FALSE(readSettings("/nonexistent/file.json", error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("The command line") {
    const auto parse = [](std::vector<const char*> arguments, Options& options) {
        arguments.insert(arguments.begin(), "aes67-audiod");
        std::string error;
        const bool good =
            parseOptions(static_cast<int>(arguments.size()), arguments.data(), options, error);
        CHECK(good == error.empty());
        return good;
    };
    Options plain;
    CHECK(parse({}, plain));
    CHECK(plain.configPath == "/etc/aes67/aes67-audiod.json");
    CHECK_FALSE(plain.checkOnly);
    Options given;
    CHECK(parse({"--config", "x.json", "--check"}, given));
    CHECK(given.configPath == "x.json");
    CHECK(given.checkOnly);
    Options refused;
    CHECK_FALSE(parse({"--config"}, refused));
    CHECK_FALSE(parse({"--chek"}, refused));
}
