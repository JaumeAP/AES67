//
// LoopbackMulticast.h
// AES67 core - test support
// Multicast over the loopback, for the suites that send to a group and have
// something on the same machine hear it.
//
// Not every machine carries it; on one that does not such a suite has nothing
// to say. That is asked of plain sockets, so that a listener under test which
// hears nothing is not taken for such a machine.
//
#pragma once

#include "doctest.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdint>
#include <string>

namespace AES67 {
namespace TestSupport {

/// Sends this over the loopback to a group, once.
inline void sendToGroup(uint32_t address, uint16_t port, const std::string& packet) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    REQUIRE(fd >= 0);
    in_addr loopback{};
    loopback.s_addr = htonl(INADDR_LOOPBACK);
    ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &loopback, sizeof(loopback));
    sockaddr_in group{};
    group.sin_family = AF_INET;
    group.sin_port = htons(port);
    group.sin_addr.s_addr = htonl(address);
    (void)::sendto(fd, packet.data(), packet.size(), 0,
                   reinterpret_cast<const sockaddr*>(&group), sizeof(group));
    ::close(fd);
}

/// Whether this machine carries none. Asked once, and said in the test's
/// output every time.
inline bool noMulticast() {
    static const bool none = [] {
        constexpr uint32_t kGroup = 0xEFFF50FA;  // 239.255.80.250
        const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in here{};
        here.sin_family = AF_INET;
        here.sin_addr.s_addr = htonl(INADDR_ANY);
        socklen_t size = sizeof(here);
        ip_mreq membership{};
        membership.imr_multiaddr.s_addr = htonl(kGroup);
        membership.imr_interface.s_addr = htonl(INADDR_LOOPBACK);
        const timeval patience{1, 0};
        REQUIRE(::bind(fd, reinterpret_cast<const sockaddr*>(&here), sizeof(here)) == 0);
        REQUIRE(::getsockname(fd, reinterpret_cast<sockaddr*>(&here), &size) == 0);
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
        ::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership));
        sendToGroup(kGroup, ntohs(here.sin_port), "x");
        char byte = 0;
        const bool heard = ::recv(fd, &byte, 1, 0) == 1;
        ::close(fd);
        return !heard;
    }();
    if (none) MESSAGE("no multicast over the loopback on this host; nothing was checked");
    return none;
}

} // namespace TestSupport
} // namespace AES67
