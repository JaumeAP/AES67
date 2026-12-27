//
// SocketDeadline.h
// AES67 RAVENNA session layer
//
// One moment by which a whole exchange with a server is over, connecting
// included. SO_RCVTIMEO bounds each recv() and not their sum: a server that
// sends a byte a second holds a client with a timeout of three seconds for as
// long as it likes.
//
// What it does not bound is the lookup of a name, getaddrinfo(), which the
// resolver gives no timeout to.
//
#pragma once

#include <sys/socket.h>
#include <sys/types.h>

#include <chrono>
#include <cstddef>

namespace AES67 {

using SocketDeadline = std::chrono::steady_clock::time_point;

inline SocketDeadline deadlineAfter(int timeoutMs) {
    return std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
}

/// A TCP connection, or -1 when there is none by then. The socket blocks, and
/// a send on it takes no longer than the time that was left.
int connectBefore(SocketDeadline deadline, const sockaddr* address, socklen_t length);

/// What recv() gives. -1 with errno ETIMEDOUT when nothing came by then.
ssize_t receiveBefore(SocketDeadline deadline, int fd, void* buffer, size_t size);

} // namespace AES67
