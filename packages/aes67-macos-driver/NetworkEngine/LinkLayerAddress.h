// Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.
//
// LinkLayerAddress.h
// The one thing getifaddrs() reports differently on macOS and Linux: the
// entry that carries an interface's hardware address. macOS calls the family
// AF_LINK and the structure sockaddr_dl; Linux calls them AF_PACKET and
// sockaddr_ll. Everything else the PTP and interface code asks of getifaddrs()
// is the same on both. The address itself is read in aes67-ravenna, by
// hardwareAddressOf().
//

#pragma once

#include <ifaddrs.h>
#include <sys/socket.h>

#ifdef __APPLE__
#include <net/if_dl.h>
#else
#include <net/if_arp.h>
#include <netpacket/packet.h>
#endif

namespace AES67 {

/// Whether this getifaddrs() entry is the link-layer one of an interface.
/// On Linux the loopback has such an entry too, so its hardware type is
/// checked: only Ethernet (and Wi-Fi, which presents itself as it) counts.
inline bool isLinkLayerEntry(const struct ifaddrs& entry) {
    if (entry.ifa_addr == nullptr) return false;
#ifdef __APPLE__
    return entry.ifa_addr->sa_family == AF_LINK;
#else
    if (entry.ifa_addr->sa_family != AF_PACKET) return false;
    return reinterpret_cast<const struct sockaddr_ll*>(entry.ifa_addr)->sll_hatype == ARPHRD_ETHER;
#endif
}

} // namespace AES67
