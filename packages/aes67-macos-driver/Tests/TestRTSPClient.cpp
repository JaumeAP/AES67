//
// TestRTSPClient.cpp
// AES67 macOS Driver
//
// The half of the RTSP client that reads a URL somebody else wrote. The
// messages are Ravenna::RtspCodec's, and aes67-ravenna's TestRtspCodec pins
// those.
//
// It was at zero coverage until 2026-09-04, and it has already produced a
// defect -- a std::stoi on a port that is not a number -- which inside
// coreaudiod is std::terminate for the whole audio daemon. What follows is
// mostly about what it refuses.
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/RTSPClient.h"

#include <string>

using namespace AES67;

namespace {

struct URL {
    std::string host;
    uint16_t port{0};
    std::string path;
    bool parsed{false};
};

URL split(const std::string& url) {
    URL out;
    out.parsed = RTSPClient::parseURL(url, out.host, out.port, out.path);
    return out;
}

} // namespace

TEST_CASE("A URL splits into host, port and path") {
    const URL full = split("rtsp://192.168.1.50:8554/by-name/Studio%20Mic");
    REQUIRE(full.parsed);
    CHECK(full.host == "192.168.1.50");
    CHECK(full.port == 8554);
    CHECK(full.path == "/by-name/Studio%20Mic");

    // No port: RTSP's own default, not zero.
    const URL defaulted = split("rtsp://cp850.local/stream");
    REQUIRE(defaulted.parsed);
    CHECK(defaulted.host == "cp850.local");
    CHECK(defaulted.port == 554);
    CHECK(defaulted.path == "/stream");

    // No path: the root.
    const URL bare = split("rtsp://cp850.local");
    REQUIRE(bare.parsed);
    CHECK(bare.host == "cp850.local");
    CHECK(bare.path == "/");

    // RFC 3986 sec 3.1: a scheme is the same in any case.
    const URL shouted = split("RTSP://cp850.local:8554/stream");
    REQUIRE(shouted.parsed);
    CHECK(shouted.host == "cp850.local");
    CHECK(shouted.port == 8554);
    CHECK_FALSE(split("http://cp850.local/stream").parsed);
}

TEST_CASE("A port that is not a port is refused, not guessed") {
    // std::stoi threw on each of these, and a URL reaches this from a
    // settings file or a controller.
    CHECK_FALSE(split("rtsp://host:notaport/stream").parsed);
    CHECK_FALSE(split("rtsp://host:/stream").parsed);
    CHECK_FALSE(split("rtsp://host:99999/stream").parsed);
    CHECK_FALSE(split("rtsp://host:0/stream").parsed);
    CHECK_FALSE(split("rtsp://host:554abc/stream").parsed);
    CHECK_FALSE(split("rtsp://host:99999999999999999999/stream").parsed);
}

TEST_CASE("A URL that is not one is refused, not repaired") {
    // RFC 2326 sec 3.2: a host, and a port that is digits and nothing else.
    // strtoul() skips blanks and takes a sign, so two of these named port 80.
    CHECK_FALSE(split("rtsp://h: 80/x").parsed);
    CHECK_FALSE(split("rtsp://h:+80/x").parsed);
    CHECK_FALSE(split("rtsp://h:\t80/x").parsed);
    CHECK_FALSE(split("rtsp:///x").parsed);
    CHECK_FALSE(split("rtsp://:554/x").parsed);
    CHECK_FALSE(split("rtsp://").parsed);
    CHECK_FALSE(split("rtsp://a b/x").parsed);

    // RFC 3986 sec 3.2.2: none of these is in a host either.
    CHECK_FALSE(split("rtsp://h\r\nCSeq: 9/x").parsed);
    CHECK_FALSE(split("rtsp://h\ty/x").parsed);
    CHECK_FALSE(split("rtsp://h\x7F/x").parsed);
    CHECK_FALSE(split(std::string("rtsp://h\0y/x", 12)).parsed);

    // A path is taken as it is written. The request line is where it is
    // escaped, and TestDaemonRTSPInterop reads that off the wire.
    CHECK(split("rtsp://h:554/Studio Mic").path == "/Studio Mic");

    // The same shapes, well formed.
    CHECK(split("rtsp://h:80/x").parsed);
    CHECK(split("rtsp://h/x%20y").parsed);
}

TEST_CASE("A host is looked up as it was written") {
    // The resolver is given the name as it was written: "%C3%BC" is no name.
    const RTSPClient international("rtsp://m\xC3\xBCnchen.local:8554/by-name/Studio Mic");
    CHECK(international.host() == "m\xC3\xBCnchen.local");

    // Escaping a blank in a host would make a name of something that is not.
    CHECK(RTSPClient("rtsp://studio mic/x").host().empty());
}
