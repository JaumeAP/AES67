//
// SocketDeadline.cpp
// AES67 RAVENNA session layer
//

#include "Ravenna/SocketDeadline.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/time.h>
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

/// Whether the socket is ready for `events` by then.
bool readyBefore(SocketDeadline deadline, int fd, short events) {
    while (true) {
        struct pollfd waiting {};
        waiting.fd = fd;
        waiting.events = events;
        const int ready = ::poll(&waiting, 1, millisecondsLeft(deadline));
        if (ready > 0) return true;
        if (ready < 0 && errno == EINTR) continue;
        return false;
    }
}

} // namespace

int connectBefore(SocketDeadline deadline, const sockaddr* address, socklen_t length) {
    const int fd = ::socket(address->sa_family, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    // SO_SNDTIMEO does not bound connect(): a host that answers nothing at
    // all -- unplugged, firewalled, an address with nobody behind it -- takes
    // the operating system's own retry sequence, over a minute, and whatever
    // asked for this waits the whole of it. So the connect is made
    // non-blocking and waited for no longer than the rest of the exchange.
    const int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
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
    ::fcntl(fd, F_SETFL, flags);

    // At least a millisecond: none at all means for ever here.
    const int left = std::max(1, millisecondsLeft(deadline));
    struct timeval timeout {};
    timeout.tv_sec = left / 1000;
    timeout.tv_usec = static_cast<decltype(timeout.tv_usec)>(left % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    return fd;
}

ssize_t receiveBefore(SocketDeadline deadline, int fd, void* buffer, size_t size) {
    // The clock first: with a server that always has another byte ready, the
    // wait would never be the thing that ends this.
    if (std::chrono::steady_clock::now() >= deadline || !readyBefore(deadline, fd, POLLIN)) {
        errno = ETIMEDOUT;
        return -1;
    }
    return ::recv(fd, buffer, size, 0);
}

} // namespace AES67
