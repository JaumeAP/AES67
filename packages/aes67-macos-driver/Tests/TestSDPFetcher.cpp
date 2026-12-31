//
// TestSDPFetcher.cpp
// AES67 macOS Driver
//
// Fetching a session description from where the gear publishes it, over
// real loopback sockets: a description that only ever came from a local
// file is a description somebody had to copy across by hand.
//
// The hostile cases are the point as much as the happy one. Whatever
// answers at the other end is not ours, this code is linked into
// coreaudiod, and an escaped exception there takes the system audio
// daemon with it: a garbage status line, a Content-Length in megabytes
// and a body that never ends all have to come back as an error string.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/SDPParser.h"

#include "support/LoopbackSocket.h"

#include "NetworkEngine/Discovery/SDPFetcher.h"
#include "NetworkEngine/Discovery/RTSPServer.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

using namespace AES67;

namespace {

/// How long looking up a name takes, and how many times it was done.
std::chrono::milliseconds lookupTakes{0};
std::atomic<int> lookups{0};

/// Makes it slow for as long as it is there.
struct SlowLookup {
    explicit SlowLookup(std::chrono::milliseconds time) {
        lookups = 0;
        lookupTakes = time;
    }
    ~SlowLookup() { lookupTakes = std::chrono::milliseconds(0); }
};

} // namespace

/// The library calls this one, as the program's own functions come before the
/// system's: the system's answer, after a while.
extern "C" int getaddrinfo(const char* host, const char* service, const struct addrinfo* hints,
                           struct addrinfo** result) {
    ++lookups;
    std::this_thread::sleep_for(lookupTakes);
    static const auto real =
        reinterpret_cast<decltype(&getaddrinfo)>(::dlsym(RTLD_NEXT, "getaddrinfo"));
    return real(host, service, hints, result);
}

namespace {

const std::string kSDP =
    "v=0\r\n"
    "o=- 1 1 IN IP4 192.168.0.16\r\n"
    "s=Studio Mic 1\r\n"
    "c=IN IP4 239.69.0.1/32\r\n"
    "t=0 0\r\n"
    "m=audio 5004 RTP/AVP 96\r\n"
    "a=rtpmap:96 L24/48000/2\r\n"
    "a=ptime:1\r\n";

/// A one-shot HTTP server on an ephemeral loopback port. It answers the
/// first connection with whatever raw response the test hands it, so a
/// malformed answer is as easy to stage as a well-formed one.
class OneShotHTTP {
public:
    explicit OneShotHTTP(std::string rawResponse)
        : response_(std::move(rawResponse)) {}

    ~OneShotHTTP() { stop(); }

    bool start() {
        if (!listener_.open(1)) return false;

        thread_ = std::thread([this] {
            const int client = ::accept(listener_.fd(), nullptr, nullptr);
            if (client < 0) return;
            char scratch[2048];
            ::recv(client, scratch, sizeof(scratch), 0);   // the request, unread
            ::send(client, response_.data(), response_.size(), 0);
            ::close(client);                               // close ends the body
        });
        return true;
    }

    void stop() {
        listener_.close();
        if (thread_.joinable()) thread_.join();
    }

    uint16_t port() const { return listener_.port(); }

private:
    std::string response_;
    TestSupport::LoopbackListener listener_;
    std::thread thread_;
};

std::string httpAnswer(const std::string& body, const char* status = "200 OK",
                       bool withLength = true) {
    std::string head = std::string("HTTP/1.1 ") + status + "\r\n"
                     + "Content-Type: application/sdp\r\n";
    if (withLength) head += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    return head + "\r\n" + body;
}

std::string writeTempSDP(const std::string& contents) {
    // mkstemp() rather than tmpnam(): tmpnam() returns a name and leaves the
    // creation to the caller, so anything else on the machine can win the
    // race and have this write follow a symlink of its choosing. mkstemp()
    // creates the file itself, exclusively, and hands back the descriptor.
    char tmpl[] = "/tmp/aes67-sdp-XXXXXX";
    const int fd = ::mkstemp(tmpl);
    REQUIRE(fd >= 0);
    const std::string path(tmpl);

    // SDPFetcher is given a path, not a descriptor, so the file is written
    // through a stream and the descriptor is closed once it exists: the name
    // is now ours, which is what the race was about.
    ::close(fd);

    std::ofstream out(path);
    out << contents;
    out.close();
    return path;
}

std::vector<RTSPPublishedStream> rtspProvider() {
    RTSPPublishedStream entry;
    entry.path = "/";
    entry.sdp = kSDP;
    return {entry};
}

} // namespace

TEST_CASE("A URL Splits Into Its Pieces") {
    SDPFetcher::URLParts parts;

    REQUIRE(SDPFetcher::parseURL("http://192.168.0.16/session.sdp", parts));
    CHECK(parts.scheme == "http");
    CHECK(parts.host == "192.168.0.16");
    CHECK(parts.port == 80);
    CHECK(parts.path == "/session.sdp");

    REQUIRE(SDPFetcher::parseURL("RTSP://cp850.local:8554/by-name/Mic", parts));
    CHECK(parts.scheme == "rtsp");        // the scheme is compared lowercased
    CHECK(parts.host == "cp850.local");
    CHECK(parts.port == 8554);
    CHECK(parts.path == "/by-name/Mic");

    // No path at all still addresses the root.
    REQUIRE(SDPFetcher::parseURL("rtsp://10.0.0.5", parts));
    CHECK(parts.port == 554);
    CHECK(parts.path == "/");

    // A bare path is not a failure: it is what every settings file held
    // before this existed.
    REQUIRE(SDPFetcher::parseURL("/etc/aes67/session.sdp", parts));
    CHECK(parts.scheme.empty());
    CHECK(parts.path == "/etc/aes67/session.sdp");

    REQUIRE(SDPFetcher::parseURL("file:///etc/aes67/session.sdp", parts));
    CHECK(parts.scheme == "file");
    CHECK(parts.path == "/etc/aes67/session.sdp");

    // Refused outright, without a socket being opened.
    CHECK_FALSE(SDPFetcher::parseURL("ftp://host/file.sdp", parts));
    CHECK_FALSE(SDPFetcher::parseURL("http://:80/x", parts));
    CHECK_FALSE(SDPFetcher::parseURL("http://host:0/x", parts));
    CHECK_FALSE(SDPFetcher::parseURL("http://host:99999/x", parts));
    CHECK_FALSE(SDPFetcher::parseURL("http://host:eighty/x", parts));
    // RFC 3986 sec 3.2.3: a port is digits, with no sign and no blank.
    CHECK_FALSE(SDPFetcher::parseURL("http://host:+80/x", parts));
    CHECK_FALSE(SDPFetcher::parseURL("http://host: 80/x", parts));
    CHECK_FALSE(SDPFetcher::parseURL("http://host:-80/x", parts));
    CHECK_FALSE(SDPFetcher::parseURL("http://host:80x/x", parts));
    // Nor is there a blank or a control character in a host (sec 3.2.2).
    CHECK_FALSE(SDPFetcher::parseURL("http://a host/x", parts));
    CHECK_FALSE(SDPFetcher::parseURL("http://host\r\nX: y/x", parts));
    CHECK_FALSE(SDPFetcher::parseURL("", parts));
}

TEST_CASE("A Local File Reads The Same Either Way") {
    const std::string path = writeTempSDP(kSDP);

    const auto bare = SDPFetcher::fetch(path);
    REQUIRE(bare.ok());
    CHECK(bare.text == kSDP);

    const auto viaScheme = SDPFetcher::fetch("file://" + path);
    REQUIRE(viaScheme.ok());
    CHECK(viaScheme.text == kSDP);

    std::remove(path.c_str());

    const auto gone = SDPFetcher::fetch(path);
    CHECK_FALSE(gone.ok());
    CHECK(gone.text.empty());
    CHECK(gone.error.find("cannot open") != std::string::npos);
}

TEST_CASE("An Empty File Is An Error, Not An Empty Description") {
    const std::string path = writeTempSDP("");
    const auto result = SDPFetcher::fetch(path);
    std::remove(path.c_str());
    CHECK_FALSE(result.ok());
    CHECK(result.error.find("empty file") != std::string::npos);
}

TEST_CASE("HTTP Brings Back What The Server Published") {
    OneShotHTTP server(httpAnswer(kSDP));
    REQUIRE(server.start());

    const auto result = SDPFetcher::fetch(
        "http://127.0.0.1:" + std::to_string(server.port()) + "/session.sdp");
    REQUIRE(result.ok());
    CHECK(result.text == kSDP);
}

TEST_CASE("HTTP Without Content-Length Still Reads To The Close") {
    OneShotHTTP server(httpAnswer(kSDP, "200 OK", /*withLength=*/false));
    REQUIRE(server.start());

    const auto result = SDPFetcher::fetch(
        "http://127.0.0.1:" + std::to_string(server.port()) + "/");
    REQUIRE(result.ok());
    CHECK(result.text == kSDP);
}

TEST_CASE("HTTP In Chunks Brings Back The Whole Description") {
    // RFC 9112 sec 7.1, cut in the middle of a line.
    OneShotHTTP server("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nA\r\n" +
                       kSDP.substr(0, 10) + "\r\n" + [] {
                           char size[16];
                           std::snprintf(size, sizeof(size), "%zx", kSDP.size() - 10);
                           return std::string(size);
                       }() + "\r\n" + kSDP.substr(10) + "\r\n0\r\n\r\n");
    REQUIRE(server.start());

    const auto result = SDPFetcher::fetch(
        "http://127.0.0.1:" + std::to_string(server.port()) + "/");
    CHECK(result.error == "");
    CHECK(result.text == kSDP);
}

TEST_CASE("HTTP Failures Come Back Named") {
    SUBCASE("a 404 is not a description") {
        OneShotHTTP server(httpAnswer("nothing here", "404 Not Found"));
        REQUIRE(server.start());
        const auto result = SDPFetcher::fetch(
            "http://127.0.0.1:" + std::to_string(server.port()) + "/missing.sdp");
        CHECK_FALSE(result.ok());
        CHECK(result.error.find("HTTP 404") != std::string::npos);
    }

    SUBCASE("a garbage status line does not throw") {
        OneShotHTTP server("HTTP/1.1 not-a-number OK\r\n\r\nbody");
        REQUIRE(server.start());
        const auto result = SDPFetcher::fetch(
            "http://127.0.0.1:" + std::to_string(server.port()) + "/");
        CHECK_FALSE(result.ok());
        CHECK(result.error.find("status line") != std::string::npos);
    }

    SUBCASE("a body announced in megabytes is refused") {
        OneShotHTTP server("HTTP/1.1 200 OK\r\nContent-Length: 99999999\r\n\r\nshort");
        REQUIRE(server.start());
        const auto result = SDPFetcher::fetch(
            "http://127.0.0.1:" + std::to_string(server.port()) + "/");
        CHECK_FALSE(result.ok());
        CHECK(result.error.find("will not read") != std::string::npos);
    }

    SUBCASE("a head with no end of head is not a description") {
        OneShotHTTP server("HTTP/1.1 200 OK\r\nContent-Type: application/sdp\r\n");
        REQUIRE(server.start());
        const auto result = SDPFetcher::fetch(
            "http://127.0.0.1:" + std::to_string(server.port()) + "/");
        CHECK_FALSE(result.ok());
        CHECK(result.error.find("malformed") != std::string::npos);
    }

    SUBCASE("a 200 with nothing in it is an error") {
        OneShotHTTP server(httpAnswer(""));
        REQUIRE(server.start());
        const auto result = SDPFetcher::fetch(
            "http://127.0.0.1:" + std::to_string(server.port()) + "/");
        CHECK_FALSE(result.ok());
        CHECK(result.error.find("empty body") != std::string::npos);
    }

    SUBCASE("nobody listening is an error, not a wait") {
        // Port 1 on loopback: nothing binds it, so connect() refuses at once.
        const auto result = SDPFetcher::fetch("http://127.0.0.1:1/", 500);
        CHECK_FALSE(result.ok());
        CHECK(result.error.find("cannot connect") != std::string::npos);
    }
}

TEST_CASE("RTSP DESCRIBE Is A Source Like Any Other") {
    RTSPServer server(0);
    REQUIRE(server.start(rtspProvider));

    const auto result = SDPFetcher::fetch(
        "rtsp://127.0.0.1:" + std::to_string(server.boundPort()) + "/");
    REQUIRE(result.ok());
    CHECK(result.text.find("s=Studio Mic 1") != std::string::npos);

    const auto missing = SDPFetcher::fetch(
        "rtsp://127.0.0.1:" + std::to_string(server.boundPort()) + "/by-name/Nothing");
    CHECK_FALSE(missing.ok());
    CHECK_FALSE(missing.error.empty());

    // The scheme is the same one in capitals (RFC 3986 sec 3.1).
    const auto shouted = SDPFetcher::fetch(
        "RTSP://127.0.0.1:" + std::to_string(server.boundPort()) + "/");
    CHECK(shouted.error == "");
    CHECK(shouted.text.find("s=Studio Mic 1") != std::string::npos);

    // A tab in the path is escaped and asked for: that server does not have it.
    const auto tabbed = SDPFetcher::fetch(
        "rtsp://127.0.0.1:" + std::to_string(server.boundPort()) + "/by\tname");
    CHECK(tabbed.error.find("RTSP 404") != std::string::npos);

    // A host that cannot be one is said to be that, and not a server that did
    // not answer.
    const auto refused = SDPFetcher::fetch("rtsp://studio mic/by-name/x");
    CHECK_FALSE(refused.ok());
    CHECK(refused.error.find("not a URL") != std::string::npos);

    server.stop();
}

TEST_CASE("RTSP Lines May End In A Bare Line Feed") {
    OneShotHTTP server("RTSP/1.0 200 OK\nCSeq: 1\nContent-Length: " +
                       std::to_string(kSDP.size()) + "\n\n" + kSDP);
    REQUIRE(server.start());
    const auto result = SDPFetcher::fetch(
        "rtsp://127.0.0.1:" + std::to_string(server.port()) + "/");
    CHECK(result.error == "");
    CHECK(result.text == kSDP);
}

TEST_CASE("An RTSP Answer With No Length Has No Body") {
    // RFC 2326 sec 12.14. What came with the head may be the first piece only.
    OneShotHTTP server("RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\n" + kSDP);
    REQUIRE(server.start());
    const auto result = SDPFetcher::fetch(
        "rtsp://127.0.0.1:" + std::to_string(server.port()) + "/");
    CHECK(result.text.empty());
    CHECK(result.error.find("empty DESCRIBE body") != std::string::npos);
}

TEST_CASE("An RTSP Description That Is Refused Says Which Line") {
    std::string sdp = kSDP;
    const size_t at = sdp.find("m=audio ");
    REQUIRE(at != std::string::npos);
    sdp.replace(at, 8, "m=audio x");
    std::string why;
    REQUIRE_FALSE(AES67::SDPParser::parseString(sdp, &why).has_value());
    REQUIRE_FALSE(why.empty());

    OneShotHTTP server("RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: " +
                       std::to_string(sdp.size()) + "\r\n\r\n" + sdp);
    REQUIRE(server.start());
    const auto result = SDPFetcher::fetch(
        "rtsp://127.0.0.1:" + std::to_string(server.port()) + "/");
    CHECK_FALSE(result.ok());
    CHECK(result.error.find(why) != std::string::npos);
}

TEST_CASE("An RTSP Answer That Breaks Off Is Not A Description") {
    // What did come reads as a whole one.
    std::string length = std::to_string(kSDP.size() + 10);
    SUBCASE("it is shorter than it says") {}
    SUBCASE("it says two lengths") { length += "\r\nContent-Length: 60"; }
    OneShotHTTP server("RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: " + length + "\r\n\r\n" +
                       kSDP);
    REQUIRE(server.start());
    const auto result = SDPFetcher::fetch(
        "rtsp://127.0.0.1:" + std::to_string(server.port()) + "/");
    CHECK_FALSE(result.ok());
    CHECK(result.text.empty());
    CHECK(result.error.find("no usable answer") != std::string::npos);
}

TEST_CASE("A Server That Drips Is Not Waited For Byte By Byte") {
    // Each byte is well within the timeout, and all of them together are not.
    std::signal(SIGPIPE, SIG_IGN);
    std::string scheme;
    std::string answer;
    SUBCASE("http, in the body") {
        scheme = "http";
        answer = "HTTP/1.1 200 OK\r\nContent-Length: 1000\r\n\r\n";
    }
    SUBCASE("http, in the head") {
        scheme = "http";
        answer = "HTTP/1.1 200 OK\r\nX: ";
    }
    SUBCASE("rtsp, in the body") {
        scheme = "rtsp";
        answer = "RTSP/1.0 200 OK\r\nContent-Length: 1000\r\n\r\n";
    }
    SUBCASE("rtsp, in the head") {
        scheme = "rtsp";
        answer = "RTSP/1.0 200 OK\r\nX: ";
    }
    TestSupport::LoopbackListener listener;
    REQUIRE(listener.open(1));
    std::thread server([&] {
        const int client = ::accept(listener.fd(), nullptr, nullptr);
        if (client < 0) return;
        char scratch[2048];
        ::recv(client, scratch, sizeof(scratch), 0);
        ::send(client, answer.data(), answer.size(), 0);
        for (int i = 0; i < 40; ++i) {  // four seconds of it
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (::send(client, "v", 1, 0) < 0) break;
        }
        ::close(client);
    });
    const auto begun = std::chrono::steady_clock::now();
    const auto result = SDPFetcher::fetch(
        scheme + "://127.0.0.1:" + std::to_string(listener.port()) + "/", 400);
    const auto took = std::chrono::steady_clock::now() - begun;
    server.join();
    CHECK_FALSE(result.ok());
    CHECK_FALSE(result.error.empty());
    CHECK(took >= std::chrono::milliseconds(400));
    CHECK(took < std::chrono::milliseconds(2000));
}

TEST_CASE("A Slow Lookup Does Not Use Up The Time For The Exchange") {
    const SlowLookup slow(std::chrono::milliseconds(400));
    SUBCASE("http") {
        OneShotHTTP server(httpAnswer(kSDP));
        REQUIRE(server.start());
        const auto result = SDPFetcher::fetch(
            "http://127.0.0.1:" + std::to_string(server.port()) + "/", 300);
        CHECK(result.error == "");
        CHECK(result.text == kSDP);
    }
    SUBCASE("rtsp") {
        RTSPServer server(0);
        REQUIRE(server.start(rtspProvider));
        const auto result = SDPFetcher::fetch(
            "rtsp://127.0.0.1:" + std::to_string(server.boundPort()) + "/", 300);
        CHECK(result.error == "");
        CHECK(result.text.find("s=Studio Mic 1") != std::string::npos);
        server.stop();
    }
    // Or the slow one was never asked, and nothing was tested.
    REQUIRE(lookups >= 1);
}

TEST_CASE("HTTPS Says So Instead Of Failing Late") {
    const auto result = SDPFetcher::fetch("https://cp850.local/session.sdp");
    CHECK_FALSE(result.ok());
    CHECK(result.error.find("https") != std::string::npos);
    CHECK(result.error.find("TLS") != std::string::npos);
}
