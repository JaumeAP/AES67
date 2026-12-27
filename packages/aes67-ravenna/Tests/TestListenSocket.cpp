//
// TestListenSocket.cpp
// AES67 RAVENNA
//
// The listening socket both servers in this package open, and what they say
// about the port afterwards.
//
// The port a server reports is not a detail: ravenna-announce hands it to
// mdns.start(), which writes it into the SRV record every client on the
// segment resolves. A server that failed to start and still reports its old
// port advertises one nothing is listening on, which is exactly the failure
// the getsockname-on-port-0 branch below exists to prevent in the other
// direction.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Ravenna/HttpServer.h"
#include "Ravenna/ListenSocket.h"
#include "Ravenna/RtspServer.h"
#include "Ravenna/SessionCatalogue.h"
#include "support/RudeClient.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

using namespace AES67::Ravenna;

namespace {

/// A handler that is never reached: nothing here sends a request.
HttpServer::Handler noHandler() {
    return [](const std::string&, const std::string&, const std::string&) {
        return ApiResponse{};
    };
}

/// Serves from a thread beside the client, as its program's main loop does.
class Serving {
public:
    template <typename Server>
    explicit Serving(Server& server)
        : loop_([this, &server] {
              while (!over_) {
                  server.service();
                  std::this_thread::sleep_for(std::chrono::milliseconds(5));
              }
          }) {}
    ~Serving() {
        over_ = true;
        loop_.join();
    }
    Serving(const Serving&) = delete;
    Serving& operator=(const Serving&) = delete;

private:
    std::atomic<bool> over_{false};  // before the thread that reads it
    std::thread loop_;
};

} // namespace

TEST_CASE("Port zero is answered with the port that was actually taken") {
    // The whole reason the caller is told the port back: ravenna-announce
    // passes 0 to mean "any free one" and then advertises what it got.
    uint16_t port = 0;
    int fd = -1;
    std::string error;

    REQUIRE(openListenSocket(port, fd, error));
    CHECK(fd >= 0);
    CHECK(port != 0);
    CHECK(error.empty());

    ::close(fd);
}

TEST_CASE("A socket for this host only is bound to the loopback, any other to every interface") {
    const auto boundTo = [](ListenOn reach) {
        uint16_t port = 0;
        int fd = -1;
        std::string error;
        REQUIRE(openListenSocket(port, fd, error, nullptr, reach));
        struct sockaddr_in address {};
        socklen_t length = sizeof(address);
        REQUIRE(::getsockname(fd, reinterpret_cast<struct sockaddr*>(&address), &length) == 0);
        ::close(fd);
        return ntohl(address.sin_addr.s_addr);
    };
    // RFC 1122 sec 3.2.1.3: 127/8 never leaves the host.
    CHECK(boundTo(ListenOn::ThisHostOnly) == 0x7F000001U);
    CHECK(boundTo(ListenOn::EveryInterface) == 0U);
}

TEST_CASE("A port that cannot be bound leaves nothing open and says why") {
    uint16_t port = 0;
    int fd = -1;
    std::string error;
    REQUIRE(openListenSocket(port, fd, error));

    // The same port again, from a second socket: SO_REUSEADDR does not make
    // two listeners on one port legal.
    uint16_t second = port;
    int secondFd = -1;
    std::string secondError;
    CHECK_FALSE(openListenSocket(second, secondFd, secondError));
    CHECK(secondFd == -1);
    CHECK_FALSE(secondError.empty());

    ::close(fd);
}

TEST_CASE("A server that fails to start reports no port at all") {
    // It used to: the failure path stopped clearing port_ when the socket
    // work moved into openListenSocket, so port() kept answering with the
    // port of the run before.
    HttpServer first(noHandler());
    std::string error;
    REQUIRE(first.start(0, error));
    const uint16_t taken = first.port();
    REQUIRE(taken != 0);

    HttpServer second(noHandler());
    std::string secondError;
    REQUIRE(second.start(0, secondError));
    const uint16_t held = second.port();
    REQUIRE(held != 0);

    // Now ask it for a port somebody else has. It has to forget its own.
    CHECK_FALSE(second.start(taken, secondError));
    CHECK(second.port() == 0);
    CHECK_FALSE(secondError.empty());
}

TEST_CASE("A client that leaves or does not read ends neither server") {
    const auto after = [](auto& server, bool (*client)(uint16_t, const std::string&),
                          const std::string& request) {
        std::string error;
        if (!server.start(0, error)) return false;
        const Serving serving(server);
        return client(server.port(), request);
    };
    for (const auto client : {AES67::TestSupport::outlivesAClientThatLeaves,
                              AES67::TestSupport::servesBesideAClientThatNeverReads}) {
        CAPTURE(client == AES67::TestSupport::outlivesAClientThatLeaves);
        CHECK(AES67::TestSupport::inOwnProcess([&after, client] {
                  HttpServer server(
                      [](const std::string&, const std::string&, const std::string&) {
                          return ApiResponse{200, "text/plain",
                                             std::string(AES67::TestSupport::kLongAnswer, 'a')};
                      });
                  return after(server, client, "GET / HTTP/1.1\r\n\r\n");
              }) == "");
        CHECK(AES67::TestSupport::inOwnProcess([&after, client] {
                  RavennaSession session;
                  session.name = "Long";
                  session.path = "/";
                  session.sdp = AES67::SDPParser::createDefaultTxSession(
                      std::string(AES67::TestSupport::kLongAnswer, 'a'), "192.0.2.10",
                      "239.69.0.1", 5004, 2, 48000, "L24");
                  session.mapping.deviceChannelCount = 2;
                  SessionCatalogue catalogue;
                  std::string error;
                  if (!catalogue.add(session, error)) return false;
                  RtspServer server(catalogue);
                  return after(server, client, "DESCRIBE / RTSP/1.0\r\nCSeq: 1\r\n\r\n");
              }) == "");
    }
}

TEST_CASE("A request that does not come whole reaches no handler") {
    using AES67::TestSupport::askOnce;
    const auto status = [](const std::string& answer) { return answer.substr(0, 12); };
    std::atomic<int> handled{0};
    HttpServer http([&handled](const std::string&, const std::string&, const std::string& body) {
        ++handled;
        return ApiResponse{200, "text/plain", "[" + body + "]"};
    });
    std::string error;
    REQUIRE(http.start(0, error));
    const Serving servingHttp(http);
    // What is there of the body is JSON already.
    const std::string patch = "PATCH /x HTTP/1.1\r\nContent-length: ";
    const auto patched = [&](const std::string& length, const std::string& body) {
        return status(askOnce(http.port(), patch + length + "\r\n\r\n" + body));
    };
    CHECK(patched("3", "{}") == "HTTP/1.1 408");
    CHECK(patched("70000", "{}") == "HTTP/1.1 413");
    CHECK(patched("99999999999999999999999", "{}") == "HTTP/1.1 413");
    CHECK(patched("-1", "{}") == "HTTP/1.1 400");
    CHECK(patched("two", "{}") == "HTTP/1.1 400");
    CHECK(patched("", "{}") == "HTTP/1.1 400");
    // RFC 9112 sec 6.3 and 6.1: two lengths, one beside a coding, and a coding,
    // of which the servers read none.
    CHECK(patched("2\r\nContent-Length: 3", "{}") == "HTTP/1.1 400");
    CHECK(patched("2\r\nTransfer-Encoding: chunked", "{}") == "HTTP/1.1 400");
    CHECK(status(askOnce(http.port(), "PATCH /x HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"
                                      "2\r\n{}\r\n0\r\n\r\n")) == "HTTP/1.1 501");
    CHECK(status(askOnce(http.port(), "PATCH /x HTTP/1.1\nContent-Length: 3\n\n{}")) ==
          "HTTP/1.1 408");
    CHECK(status(askOnce(http.port(), "GET /x HTTP/1.1\r\n")) == "HTTP/1.1 408");
    CHECK(status(askOnce(http.port(), std::string(70000, 'x'))) == "HTTP/1.1 413");
    // More than any socket holds: the answer gets there all the same.
    constexpr size_t kLong = 8 * 1024 * 1024;
    CHECK(patched(std::to_string(kLong), std::string(kLong, 'x')) == "HTTP/1.1 413");
    CHECK(handled.load() == 0);

    CHECK(patched("2", "{}") == "HTTP/1.1 200");
    CHECK(status(askOnce(http.port(), "GET /x HTTP/1.1\n\n")) == "HTTP/1.1 200");
    CHECK(status(askOnce(http.port(), "GET /x HTTP/1.1\r\n"
                                      "X-Uncompressed-Content-Length: 500\r\n\r\n")) ==
          "HTTP/1.1 200");
    CHECK(patched("2\r\nContent-Length: 2", "{}") == "HTTP/1.1 200");
    CHECK(handled.load() == 4);
    // The body is as long as it said, whatever comes with it.
    CHECK(askOnce(http.port(), patch + "2\r\n\r\n{}GET /y").find("\r\n\r\n[{}]") !=
          std::string::npos);

    const SessionCatalogue catalogue;
    RtspServer rtsp(catalogue);
    REQUIRE(rtsp.start(0, error));
    const Serving servingRtsp(rtsp);
    const std::string describe = "DESCRIBE /by-name/Mic RTSP/1.0\r\nCSeq: 1\r\n";
    CHECK(askOnce(rtsp.port(), describe) == "");
    CHECK(askOnce(rtsp.port(), describe + "\r\n") != "");
}

TEST_CASE("A client that falls silent holds up the next one for a moment only") {
    HttpServer server([](const std::string&, const std::string&, const std::string&) {
        return ApiResponse{200, "text/plain", "done"};
    });
    std::string error;
    REQUIRE(server.start(0, error));
    const Serving serving(server);
    const int silent =
        AES67::TestSupport::askWithoutReading(server.port(), "GET /x HTTP/1.1\r\n");
    REQUIRE(silent >= 0);
    const auto begun = std::chrono::steady_clock::now();
    const std::string answer =
        AES67::TestSupport::askOnce(server.port(), "GET /x HTTP/1.1\r\n\r\n");
    const auto took = std::chrono::steady_clock::now() - begun;
    ::close(silent);
    CHECK(answer.rfind("HTTP/1.1 200", 0) == 0);
    CHECK(answer.find("\r\n\r\ndone") != std::string::npos);
    // 0.3 s for its request and 0.2 s for what it may still send, and not the
    // whole second the answer has.
    CHECK(took < std::chrono::milliseconds(1200));
}

TEST_CASE("The RTSP server forgets its port the same way") {
    SessionCatalogue catalogue;
    RtspServer first(catalogue);
    std::string error;
    REQUIRE(first.start(0, error));
    const uint16_t taken = first.port();
    REQUIRE(taken != 0);

    RtspServer second(catalogue);
    std::string secondError;
    REQUIRE(second.start(0, secondError));
    REQUIRE(second.port() != 0);

    CHECK_FALSE(second.start(taken, secondError));
    CHECK(second.port() == 0);
}
