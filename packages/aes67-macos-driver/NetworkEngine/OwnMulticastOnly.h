//
// OwnMulticastOnly.h
// AES67 macOS Driver - NetworkEngine
//
// A socket bound to a port hears the multicast groups it joined itself, on the
// interfaces it joined them on, and no others.
//
// That is what macOS does. Linux by default gives a socket bound to INADDR_ANY
// every group that ANY program on the host has joined, whatever interface it
// did so on (ip(7), IP_MULTICAST_ALL). AES67 streams share port 5004 and
// differ in their group, so two receivers on one host each got both streams;
// and a PTP slave heard the masters of a network it is not on.
//
#pragma once

#include <netinet/in.h>
#include <sys/socket.h>

namespace AES67 {

/// To call on every socket that joins a group. Nothing to do where the option
/// does not exist.
inline void hearOwnMulticastOnly(int fd) {
#ifdef IP_MULTICAST_ALL
    const int off = 0;
    // Best effort, for a kernel older than the option (2.6.31).
    (void)::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_ALL, &off, sizeof(off));
#else
    (void)fd;
#endif
}

} // namespace AES67
