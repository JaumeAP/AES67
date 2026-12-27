//
// RudeClient.h
// AES67 core - test support
// The two clients a server has to survive: one that asks and goes before the
// answer is out, and one that asks and never reads it.
//
// Both ask for something of kLongAnswer bytes: it takes the server a moment to
// put together, in which the first one goes, and no pair of socket buffers
// holds it, so for the second one the server cannot be done. The first one ends
// a server that sends without MSG_NOSIGNAL or SO_NOSIGPIPE, and the whole
// program with it, so the cases are run in a process of their own.
//
#pragma once

#include "support/LoopbackSocket.h"

#include <poll.h>
#include <sys/wait.h>

#include <functional>
#include <string>

namespace AES67 {
namespace TestSupport {

constexpr size_t kLongAnswer = size_t{16} * 1024 * 1024;

/// Runs it in a process of its own, for twenty seconds at most. Empty when it
/// gave true, or else how the process ended.
inline std::string inOwnProcess(const std::function<bool()>& body) {
    const pid_t child = ::fork();
    if (child < 0) return "no process";
    if (child == 0) {
        ::alarm(20);
        ::_exit(body() ? 0 : 1);
    }
    int status = 0;
    if (::waitpid(child, &status, 0) != child) return "lost";
    if (WIFSIGNALED(status)) return "signal " + std::to_string(WTERMSIG(status));
    return WEXITSTATUS(status) == 0 ? "" : "exit " + std::to_string(WEXITSTATUS(status));
}

/// Asks, and leaves the answer where it is. -1 when it could not ask.
inline int askWithoutReading(uint16_t port, const std::string& request) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
        ::send(fd, request.data(), request.size(), 0) != static_cast<ssize_t>(request.size())) {
        ::close(fd);
        return -1;
    }
    return fd;
}

/// Whether the server still answers after clients that asked and went with a
/// reset. Each stays a little longer than the last, so that some go when the
/// request has been read and nothing has been sent yet: the first send to
/// those is the one that raises the signal.
inline bool outlivesAClientThatLeaves(uint16_t port, const std::string& request) {
    for (int round = 0; round < 40; ++round) {
        const int fd = askWithoutReading(port, request);
        if (fd < 0) return false;
        ::usleep(static_cast<useconds_t>(round) * 250);
        // Its side is ended first: after that a send to it is EPIPE on Linux
        // too, where a reset alone gives ECONNRESET and no signal.
        ::shutdown(fd, SHUT_WR);
        const struct linger reset {1, 0};
        ::setsockopt(fd, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
        ::close(fd);
        if (askOnce(port, request).empty()) return false;
    }
    return true;
}

/// Whether the server answers somebody else, within the three seconds of
/// askOnce(), while a client that never reads is still there.
inline bool servesBesideAClientThatNeverReads(uint16_t port, const std::string& request) {
    const int fd = askWithoutReading(port, request);
    if (fd < 0) return false;
    struct pollfd answer {fd, POLLIN, 0};
    const bool begun = ::poll(&answer, 1, 5000) == 1;
    const bool answered = begun && !askOnce(port, request).empty();
    ::close(fd);
    return answered;
}

} // namespace TestSupport
} // namespace AES67
