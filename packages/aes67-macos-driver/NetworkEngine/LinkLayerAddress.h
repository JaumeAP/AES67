// Copyright © 2026 Jaume Puig. All rights reserved. See LICENSE.
//
// LinkLayerAddress.h
// The one thing getifaddrs() reports differently on macOS and Linux: the
// entry that carries an interface's hardware address. macOS calls the family
// AF_LINK and the structure sockaddr_dl; Linux calls them AF_PACKET and
// sockaddr_ll. Everything else the PTP and interface code asks of getifaddrs()
// is the same on both, so the difference is kept here and nowhere else.
//

#pragma once

#include <cstdint>
#include <cstring>
#include <ifaddrs.h>
#include <string>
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

/// Copies the interface's six-byte MAC. False when the interface does not
/// exist or has no hardware address of that length; `mac` is then untouched.
inline bool copyInterfaceMAC(const std::string& interfaceName, uint8_t mac[6]) {
    struct ifaddrs* entries = nullptr;
    if (getifaddrs(&entries) != 0) return false;
    bool found = false;
    for (struct ifaddrs* ifa = entries; ifa != nullptr; ifa = ifa->ifa_next) {
        if (!isLinkLayerEntry(*ifa) || interfaceName != ifa->ifa_name) continue;
#ifdef __APPLE__
        auto* link = reinterpret_cast<struct sockaddr_dl*>(ifa->ifa_addr);
        if (link->sdl_alen != 6) continue;
        std::memcpy(mac, LLADDR(link), 6);
#else
        const auto* link = reinterpret_cast<const struct sockaddr_ll*>(ifa->ifa_addr);
        if (link->sll_halen != 6) continue;
        std::memcpy(mac, link->sll_addr, 6);
#endif
        found = true;
        break;
    }
    freeifaddrs(entries);
    return found;
}

} // namespace AES67
