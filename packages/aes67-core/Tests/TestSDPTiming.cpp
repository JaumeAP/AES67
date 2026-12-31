//
// TestSDPTiming.cpp
// AES67 core
//
// How long the parser takes over a large description, measured with the wall
// clock and so kept apart from what it reads (TestSDPStandards).
//

#include "Driver/SDPParser.h"
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include <chrono>
#include <cstddef>
#include <string>

namespace AES67 {
namespace Tests {

TEST_CASE("Choosing among many media costs what reading them costs") {
    // Each of these is a megabyte. Reading the session's part again for every
    // media made the first take tens of seconds; read once, it takes well
    // under one, so the bound can leave room for the slowest build there is.
    const std::string head =
        "v=0\r\n"
        "o=- 1 1 IN IP4 192.168.1.50\r\n"
        "s=Studio A\r\n"
        "c=IN IP4 239.69.0.1/32\r\n"
        "t=0 0\r\n";
    constexpr size_t kHalf = 512 * 1024;
    const auto repeated = [](const std::string& lines) {
        std::string text;
        while (text.size() < kHalf) text += lines;
        return text;
    };
    std::string sdp;
    SUBCASE("many session lines, and media with port zero") {
        sdp = head + repeated("a=\n") + repeated("m=audio 0 x 0\n");
    }
    SUBCASE("a long session, and media that fail only at the last check") {
        sdp = head + "i=" + std::string(kHalf, 'x') + "\r\n" +
              repeated("m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/0/2\r\n");
    }
    SUBCASE("a long name, and no address for any media") {
        sdp = "v=0\r\ns=" + std::string(kHalf, 'x') + "\r\n" +
              repeated("m=audio 5004 RTP/AVP 10\r\n");
    }
    const auto start = std::chrono::steady_clock::now();
    CHECK_FALSE(SDPParser::parseString(sdp).has_value());
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(6));
}

} // namespace Tests
} // namespace AES67
