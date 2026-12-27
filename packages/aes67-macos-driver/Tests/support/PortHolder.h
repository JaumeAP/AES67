//
// PortHolder.h
// AES67 macOS Driver - test support
// What some other program does to a port: has it, and does not share it.
//
#pragma once

#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdint>

namespace AES67::TestSupport {

/// Has a UDP port to itself for as long as it exists, if nobody else had it.
/// Asked for port 0, one that is free.
class PortHolder {
public:
    explicit PortHolder(uint16_t port) : socket_(::socket(AF_INET, SOCK_DGRAM, 0)) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_ANY);
        address.sin_port = htons(port);
        socklen_t length = sizeof(address);
        if (::bind(socket_, reinterpret_cast<sockaddr*>(&address), length) == 0 &&
            ::getsockname(socket_, reinterpret_cast<sockaddr*>(&address), &length) == 0) {
            port_ = ntohs(address.sin_port);
        }
    }
    ~PortHolder() {
        if (socket_ >= 0) ::close(socket_);
    }
    PortHolder(const PortHolder&) = delete;
    PortHolder& operator=(const PortHolder&) = delete;

    bool holds() const { return port_ != 0; }

    /// The one it has, 0 when it has none.
    uint16_t port() const { return port_; }

private:
    int socket_;
    uint16_t port_{0};
};

} // namespace AES67::TestSupport
