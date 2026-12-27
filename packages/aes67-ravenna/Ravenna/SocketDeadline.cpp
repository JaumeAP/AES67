//
// SocketDeadline.cpp
// AES67 RAVENNA session layer
//

#include "Ravenna/SocketDeadline.h"

#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>

namespace AES67 {

namespace {

/// What is left, rounded up so that a wait of it is not over too soon.
int millisecondsLeft(SocketDeadline deadline) {
    const auto left = std::chrono::ceil<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
    return static_cast<int>(std::clamp<long long>(left.count(), 0, INT_MAX));
}

/// A send to somebody who has closed the connection raises SIGPIPE, which ends
/// the program, and for the driver that is the system's audio daemon. Linux
/// leaves it out for one send, macOS for the socket, in prepareSocket(): not
/// every version of it knows the flag. One that does needs it as well: setting
/// SO_NOSIGPIPE fails with EINVAL on a connection that is already reset.
#ifdef MSG_NOSIGNAL
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

/// Whether the socket is ready for `events` by then.
bool readyBefore(SocketDeadline deadline, int fd, short events) {
    // The clock first: poll() with no time left still finds a socket ready, so
    // with somebody who always has another byte, or always takes one, the wait
    // would never be the thing that ends an exchange.
    while (std::chrono::steady_clock::now() < deadline) {
        struct pollfd waiting {};
        waiting.fd = fd;
        waiting.events = events;
        const int ready = ::poll(&waiting, 1, millisecondsLeft(deadline));
        if (ready > 0) return true;
        if (ready < 0 && errno == EINTR) continue;
        return false;
    }
    return false;
}

/// A TCP connection, or -1 when there is none by then.
int connectBefore(SocketDeadline deadline, const sockaddr* address, socklen_t length) {
    const int fd = ::socket(address->sa_family, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    // A host that answers nothing at all -- unplugged, firewalled, an address
    // with nobody behind it -- takes the operating system's own retry
    // sequence, over a minute, and whatever asked for this waits the whole of
    // it. So the connect is made non-blocking and waited for no longer than
    // the rest of the exchange.
    prepareSocket(fd);
    bool connected = ::connect(fd, address, length) == 0;
    if (!connected && errno == EINPROGRESS && readyBefore(deadline, fd, POLLOUT)) {
        // Writable is not the same as connected: the error has to be read
        // off the socket, or a refused connection looks like a good one.
        int failure = 0;
        socklen_t size = sizeof(failure);
        connected = ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &failure, &size) == 0 && failure == 0;
    }
    if (!connected) {
        ::close(fd);
        return -1;
    }
    return fd;
}

} // namespace

void prepareSocket(int fd) {
    // Not a flag of each send: macOS does not honour MSG_DONTWAIT there, and
    // would wait for whoever does not read.
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    const int on = 1;  // see kSendFlags
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
}

int connectTo(const std::string& host, uint16_t port, int timeoutMs, SocketDeadline& deadline,
              std::string& error) {
    // getaddrinfo() and not gethostbyname(), which is not safe between threads
    // and gives an address nothing promises to be aligned.
    struct addrinfo hints {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* found = nullptr;
    const std::string portText = std::to_string(port);
    const bool known =
        ::getaddrinfo(host.c_str(), portText.c_str(), &hints, &found) == 0 && found != nullptr;
    deadline = deadlineAfter(timeoutMs);
    if (!known) {
        error = "cannot resolve " + host;
        return -1;
    }
    const int fd = connectBefore(deadline, found->ai_addr, found->ai_addrlen);
    ::freeaddrinfo(found);
    if (fd < 0) error = "cannot connect to " + host + ":" + portText;
    return fd;
}

bool sendBefore(SocketDeadline deadline, int fd, const void* data, size_t size) {
    const char* next = static_cast<const char*>(data);
    while (size > 0) {
        if (!readyBefore(deadline, fd, POLLOUT)) {
            errno = ETIMEDOUT;
            return false;
        }
        const ssize_t sent = ::send(fd, next, size, kSendFlags);
        if (sent < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
        if (sent > 0) {
            next += sent;
            size -= static_cast<size_t>(sent);
        }
    }
    return true;
}

ssize_t receiveBefore(SocketDeadline deadline, int fd, void* buffer, size_t size) {
    while (true) {
        if (!readyBefore(deadline, fd, POLLIN)) {
            errno = ETIMEDOUT;
            return -1;
        }
        const ssize_t got = ::recv(fd, buffer, size, 0);
        if (got >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) return got;
    }
}

} // namespace AES67
