//
// TestSelectWait.cpp
// AES67 macOS Driver
//
// What waitReadable() makes of poll(): the answer a receive loop acts on.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/SelectWait.h"

#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>

using namespace AES67;

namespace {

/// Two ends of one connection: what is written to one is read from the other.
struct Pair {
    int ends[2]{-1, -1};
    Pair() { REQUIRE(::socketpair(AF_UNIX, SOCK_DGRAM, 0, ends) == 0); }
    ~Pair() {
        ::close(ends[0]);
        ::close(ends[1]);
    }
    Pair(const Pair&) = delete;
    Pair& operator=(const Pair&) = delete;
    void write() const { REQUIRE(::send(ends[1], "x", 1, 0) == 1); }
};

}  // namespace

TEST_CASE("Only the socket with something to read is marked") {
    const Pair quiet;
    const Pair busy;
    struct pollfd sockets[] = {{quiet.ends[0], POLLIN, 0}, {busy.ends[0], POLLIN, 0}};
    CHECK(waitReadable(sockets, 2, 0) == SelectOutcome::Timeout);

    busy.write();
    CHECK(waitReadable(sockets, 2, 1000) == SelectOutcome::Ready);
    CHECK(sockets[0].revents == 0);
    CHECK((sockets[1].revents & POLLIN) != 0);
}

TEST_CASE("A descriptor that is not open is a failure and not something to read") {
    // poll() calls it ready, and a loop that went on to read it would spin.
    const Pair open;
    const int closed = ::dup(open.ends[0]);
    REQUIRE(closed >= 0);
    ::close(closed);
    struct pollfd sockets[] = {{open.ends[0], POLLIN, 0}, {closed, POLLIN, 0}};
    errno = 0;
    CHECK(waitReadable(sockets, 2, 1000) == SelectOutcome::Failed);
    CHECK(errno == EBADF);
}

TEST_CASE("A descriptor select() has no room for is waited for") {
    struct rlimit limit {};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit) == 0);
    struct rlimit raised = limit;
    raised.rlim_cur = FD_SETSIZE + 100;
    if (limit.rlim_cur < raised.rlim_cur) REQUIRE(::setrlimit(RLIMIT_NOFILE, &raised) == 0);

    const Pair pair;
    const int high = ::dup2(pair.ends[0], FD_SETSIZE + 50);
    REQUIRE(high == FD_SETSIZE + 50);
    fd_set readfds;
    FD_ZERO(&readfds);
    int maxFd = -1;
    CHECK_FALSE(addReadable(high, &readfds, maxFd));

    pair.write();
    struct pollfd socket {high, POLLIN, 0};
    CHECK(waitReadable(&socket, 1, 1000) == SelectOutcome::Ready);
    ::close(high);
    ::setrlimit(RLIMIT_NOFILE, &limit);
}
