#include "Ravenna/NetworkInterfaces.h"

#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <ifaddrs.h>
#include <net/if.h>
#include <sys/socket.h>
#if defined(__linux__)
#include <linux/if_packet.h>
#include <net/if_arp.h>
#else
#include <net/if_dl.h>
#endif
#ifdef __APPLE__
#include <IOKit/IOBSD.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/network/IOEthernetController.h>
#endif

#include <algorithm>
#include <cstdio>

namespace AES67::Ravenna {

namespace {

using MacAddress = std::array<uint8_t, 6>;

std::optional<MacAddress> addressFromInterfaceList(const std::string& interfaceName) {
    struct ifaddrs* list = nullptr;
    if (::getifaddrs(&list) != 0) return std::nullopt;

    std::optional<MacAddress> found;
    for (const struct ifaddrs* entry = list; entry != nullptr; entry = entry->ifa_next) {
        if (entry->ifa_addr == nullptr || interfaceName != entry->ifa_name) continue;

        const unsigned char* bytes = nullptr;
        // The link-layer address is a separate entry from the IPv4 one, under
        // the same name, and the two families are spelled differently on the
        // two systems this builds for.
#if defined(__linux__)
        if (entry->ifa_addr->sa_family != AF_PACKET) continue;
        const auto* link = reinterpret_cast<const struct sockaddr_ll*>(entry->ifa_addr);
        // Only Ethernet, and Wi-Fi, which presents itself as it.
        if (link->sll_hatype != ARPHRD_ETHER || link->sll_halen != 6) continue;
        bytes = link->sll_addr;
#else
        if (entry->ifa_addr->sa_family != AF_LINK) continue;
        const auto* link = reinterpret_cast<const struct sockaddr_dl*>(entry->ifa_addr);
        if (link->sdl_alen != 6) continue;
        bytes = reinterpret_cast<const unsigned char*>(LLADDR(link));
#endif
        found.emplace();
        std::copy_n(bytes, found->size(), found->begin());
        break;
    }

    ::freeifaddrs(list);
    return found;
}

#ifdef __APPLE__
std::optional<MacAddress> addressFromIORegistry(const std::string& interfaceName) {
    // The matching dictionary is consumed by the call that takes it.
    const io_service_t interface = IOServiceGetMatchingService(
        kIOMainPortDefault, IOBSDNameMatching(kIOMainPortDefault, 0, interfaceName.c_str()));
    if (interface == IO_OBJECT_NULL) return std::nullopt;

    // The address belongs to the controller, which the interface hangs from.
    const CFTypeRef property = IORegistryEntrySearchCFProperty(
        interface, kIOServicePlane, CFSTR(kIOMACAddress), kCFAllocatorDefault,
        kIORegistryIterateRecursively | kIORegistryIterateParents);
    IOObjectRelease(interface);
    if (property == nullptr) return std::nullopt;

    std::optional<MacAddress> found;
    if (CFGetTypeID(property) == CFDataGetTypeID()) {
        const auto data = static_cast<CFDataRef>(property);
        if (CFDataGetLength(data) == 6) {
            found.emplace();
            std::copy_n(CFDataGetBytePtr(data), found->size(), found->begin());
        }
    }
    CFRelease(property);
    return found;
}
#endif

}  // namespace

std::optional<std::array<uint8_t, 6>> hardwareAddressOf(const std::string& interfaceName) {
    std::optional<MacAddress> found = addressFromInterfaceList(interfaceName);
#ifdef __APPLE__
    if (!found || !isOwnMAC(found->data())) found = addressFromIORegistry(interfaceName);
#endif
    if (found && !isOwnMAC(found->data())) found.reset();
    return found;
}

std::optional<std::string> macAddressOf(const std::string& interfaceName) {
    const std::optional<MacAddress> address = hardwareAddressOf(interfaceName);
    if (!address) return std::nullopt;

    const MacAddress& bytes = *address;
    char text[18];
    (void)std::snprintf(text, sizeof(text), "%02x-%02x-%02x-%02x-%02x-%02x", bytes[0], bytes[1],
                        bytes[2], bytes[3], bytes[4], bytes[5]);
    return std::string(text);
}

}  // namespace AES67::Ravenna
