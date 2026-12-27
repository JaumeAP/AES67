//
// TestSocketDeadline.cpp
// AES67 RAVENNA session layer
//
// Sending under a deadline, on a connection that lives longer than one
// exchange. What is received under one is in TestHTTPClient.cpp.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Ravenna/SocketDeadline.h"
#include "support/LoopbackSocket.h"

#include <cerrno>
#include <chrono>
#include <string>
#include <thread>

using namespace AES67;

namespace {

/// A client that is connected, and the server's end of it.
struct Pair {
    TestSupport::LoopbackListener listener;
    int client{-1};
    int server{-1};
    SocketDeadline deadline;

    explicit Pair(int timeoutMs) {
        std::string error;
        REQUIRE(listener.open(1));
        client = connectTo("127.0.0.1", listener.port(), timeoutMs, deadline, error);
        REQUIRE(client >= 0);
        server = ::accept(listener.fd(), nullptr, nullptr);
        REQUIRE(server >= 0);
    }
    ~Pair() {
        ::close(client);
        ::close(server);
    }
};

const std::string kMore(32 << 20, 'x');  // than any socket buffer takes

}  // namespace

TEST_CASE("A send that nobody reads is over in time, each by its own") {
    Pair pair(10000);
    // The second exchange on the connection has another limit than the first.
    for (const int milliseconds : {300, 100}) {
        CAPTURE(milliseconds);
        const auto begun = std::chrono::steady_clock::now();
        CHECK_FALSE(sendBefore(deadlineAfter(milliseconds), pair.client, kMore.data(),
                               kMore.size()));
        CHECK(errno == ETIMEDOUT);
        const auto took = std::chrono::steady_clock::now() - begun;
        CHECK(took >= std::chrono::milliseconds(milliseconds));
        CHECK(took < std::chrono::seconds(3));
    }
}

TEST_CASE("What does not fit at once goes out as it is read") {
    Pair pair(10000);
    size_t arrived = 0;
    std::thread reader([&] {
        std::string chunk(1 << 20, '\0');
        ssize_t got = 0;
        while (arrived < kMore.size() &&
               (got = ::recv(pair.server, chunk.data(), chunk.size(), 0)) > 0) {
            arrived += static_cast<size_t>(got);
        }
    });
    CHECK(sendBefore(pair.deadline, pair.client, kMore.data(), kMore.size()));
    ::shutdown(pair.client, SHUT_WR);
    reader.join();
    CHECK(arrived == kMore.size());
}

TEST_CASE("Nobody to connect to is an error with the place in it") {
    SocketDeadline deadline;
    std::string error;
    CHECK(connectTo("127.0.0.1", 1, 500, deadline, error) == -1);
    CHECK(error == "cannot connect to 127.0.0.1:1");
}
