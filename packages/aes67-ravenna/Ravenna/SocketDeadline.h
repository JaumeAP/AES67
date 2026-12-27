//
// SocketDeadline.h
// AES67 RAVENNA session layer
//
// One moment by which something over a TCP connection is over: for a client the
// whole exchange, connecting included, and for a server the request, and then
// the answer. SO_RCVTIMEO bounds each recv() and not their sum: a peer that
// sends a byte a second holds whoever waits three seconds for each of them for
// as long as it likes.
//
// A client's time begins after the lookup of the server's name. getaddrinfo()
// takes no limit, and one that is slow must not leave nothing for the exchange.
//
#pragma once

#include <sys/types.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace AES67 {

using SocketDeadline = std::chrono::steady_clock::time_point;

inline SocketDeadline deadlineAfter(int timeoutMs) {
    return std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
}

/// Makes a socket one that does not block, which sendBefore() and
/// receiveBefore() need, and on macOS one that gives an error and no SIGPIPE for
/// sending to somebody who has gone. Linux has no such option: there the flag
/// that sendBefore() gives each send does it, and any other send() has to give
/// it too. connectTo() calls this; a server calls it with what accept() gives.
void prepareSocket(int fd);

/// Looks the host up and connects to it over TCP, with a socket that does not
/// block, for the two functions below. -1 with the reason in `error` when there
/// is no connection within `timeoutMs`, which count from the end of the lookup;
/// `deadline` is when they are over, for the rest of the exchange.
int connectTo(const std::string& host, uint16_t port, int timeoutMs, SocketDeadline& deadline,
              std::string& error);

/// Whether all of it was handed to the system by then. When not, errno says why,
/// ETIMEDOUT for the time.
bool sendBefore(SocketDeadline deadline, int fd, const void* data, size_t size);

/// What recv() gives. -1 with errno ETIMEDOUT when nothing came by then.
ssize_t receiveBefore(SocketDeadline deadline, int fd, void* buffer, size_t size);

} // namespace AES67
