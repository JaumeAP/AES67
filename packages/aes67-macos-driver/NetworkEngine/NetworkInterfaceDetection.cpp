#include <algorithm>
#include "NetworkInterfaceDetection.h"
#include "NetworkEngine/LinkLayerAddress.h"
#include <sys/socket.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <arpa/inet.h>
#include <string.h>
#include <unistd.h>

#include <cctype>

namespace AES67 {

namespace {

bool isLinkLocal(const std::string& ip) { return ip.rfind("169.254.", 0) == 0; }

/// Which of `interfaces` by their names. Empty for none.
std::string bestByName(const std::vector<std::string>& interfaces) {
    if (interfaces.empty()) return {};

    // First pass: Look for dedicated AES67/audio interface naming conventions
    for (const auto& iface : interfaces) {
        // Convert to lowercase for case-insensitive comparison
        std::string lowerName = iface;
        std::transform(lowerName.begin(), lowerName.end(), lowerName.begin(), [](char c) {
            return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        });

        if (lowerName.find("aes67") != std::string::npos ||
            lowerName.find("audio") != std::string::npos ||
            lowerName.find("ravenna") != std::string::npos ||
            lowerName.find("dante") != std::string::npos) {
            return iface;
        }
    }

    // Second pass: Prefer standard Ethernet interfaces (en0, en1, etc.)
    const auto builtIn = std::find_if(interfaces.begin(), interfaces.end(), [](const auto& iface) {
        return iface.substr(0, 2) == "en";
    });
    if (builtIn != interfaces.end()) return *builtIn;

    // Third pass: Accept other Ethernet-like interfaces
    const auto ethernetLike =
        std::find_if(interfaces.begin(), interfaces.end(), [](const auto& iface) {
            return iface.substr(0, 3) == "eth" ||      // Alternative ethernet naming
                   iface.substr(0, 4) == "thun" ||     // Thunderbolt ethernet
                   iface.substr(0, 3) == "usb";        // USB ethernet
        });
    if (ethernetLike != interfaces.end()) return *ethernetLike;

    // Fall back to first available interface
    return interfaces[0];
}

/// Those that are up, carry multicast and have an IPv4 address, loopback aside.
std::vector<NetworkInterfaceDetection::Ipv4Interface> multicastIpv4Interfaces() {
    std::vector<NetworkInterfaceDetection::Ipv4Interface> interfaces;
    struct ifaddrs* ifaddrs_ptr = nullptr;
    const struct ifaddrs* ifa = nullptr;

    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_addr == nullptr) continue;

            // Must be IPv4, active, and support multicast
            if (ifa->ifa_addr->sa_family == AF_INET &&
                (ifa->ifa_flags & IFF_UP) &&
                (ifa->ifa_flags & IFF_RUNNING) &&
                (ifa->ifa_flags & IFF_MULTICAST) &&
                (ifa->ifa_flags & IFF_LOOPBACK) == 0) {
                const auto* addr = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr);
                interfaces.push_back({ifa->ifa_name, inet_ntoa(addr->sin_addr)});
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }

    return interfaces;
}

} // namespace

std::string NetworkInterfaceDetection::getPrimaryEthernetInterface() {
    struct ifaddrs* ifaddrs_ptr = nullptr;
    const struct ifaddrs* ifa = nullptr;
    std::string primaryInterface;
    
    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_addr == nullptr) continue;
            
            // Check if it's an active ethernet interface
            if ((ifa->ifa_flags & IFF_UP) && (ifa->ifa_flags & IFF_RUNNING) && 
                (ifa->ifa_flags & IFF_LOOPBACK) == 0) {
                
                // Check if it's an ethernet interface (AF_LINK indicates data link layer info)
                if (ifa->ifa_addr->sa_family == AF_INET) {  // IPv4 interfaces
                    std::string name(ifa->ifa_name);
                    
                    // Look for ethernet interfaces (typically named en0, en1, etc.)
                    // But also check for other common names
                    if (name.substr(0, 2) == "en" ||  // Ethernet
                        name.substr(0, 3) == "eth" || // Alternative naming, 3 characters not 4:
                                                      // substr(0, 4) never equals a 3-character
                                                      // literal, so eth0 was never matched
                        name.substr(0, 4) == "thun" || // Thunderbolt Ethernet
                        name.substr(0, 3) == "usb") { // USB Ethernet
                    
                        // Prefer interfaces with actual IP addresses (not link-local)
                        const auto* addr = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr);
                        std::string ip = inet_ntoa(addr->sin_addr);
                        
                        // Skip link-local addresses (169.254.x.x)
                        if (ip.substr(0, 7) != "169.254") {
                            primaryInterface = name;
                            break;  // Return first active ethernet interface with valid IP
                        }
                    }
                }
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }
    
    return primaryInterface;
}

std::vector<std::string> NetworkInterfaceDetection::getAllInterfaces() {
    std::vector<std::string> interfaces;
    struct ifaddrs* ifaddrs_ptr = nullptr;
    const struct ifaddrs* ifa = nullptr;
    
    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_addr == nullptr) continue;
            if (ifa->ifa_addr->sa_family == AF_INET) {  // IPv4 interfaces
                std::string name(ifa->ifa_name);
                
                // Check if we already have this interface
                const bool found =
                    std::find(interfaces.begin(), interfaces.end(), name) != interfaces.end();
                
                if (!found) {
                    interfaces.push_back(name);
                }
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }
    
    return interfaces;
}

bool NetworkInterfaceDetection::isInterfaceActive(const std::string& interfaceName) {
    struct ifaddrs* ifaddrs_ptr = nullptr;
    const struct ifaddrs* ifa = nullptr;
    bool isActive = false;
    
    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_name != nullptr && interfaceName == ifa->ifa_name) {
                if ((ifa->ifa_flags & IFF_UP) && (ifa->ifa_flags & IFF_RUNNING)) {
                    isActive = true;
                    break;
                }
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }
    
    return isActive;
}

bool NetworkInterfaceDetection::isEthernetInterface(const std::string& interfaceName) {
    struct ifaddrs* ifaddrs_ptr = nullptr;
    const struct ifaddrs* ifa = nullptr;
    bool isEthernet = false;
    
    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_name != nullptr && interfaceName == ifa->ifa_name) {
                // Check if it has a link layer address (MAC address)
                if (isLinkLayerEntry(*ifa)) {
                    isEthernet = true;
                    break;
                }
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }
    
    return isEthernet;
}

std::string NetworkInterfaceDetection::getInterfaceIPAddress(const std::string& interfaceName) {
    struct ifaddrs* ifaddrs_ptr = nullptr;
    const struct ifaddrs* ifa = nullptr;
    std::string ipAddress;

    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_name != nullptr && interfaceName == ifa->ifa_name) {
                if (ifa->ifa_addr && ifa->ifa_addr->sa_family == AF_INET) {
                    const auto* addr = reinterpret_cast<const struct sockaddr_in*>(ifa->ifa_addr);
                    ipAddress = inet_ntoa(addr->sin_addr);
                    break;
                }
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }

    return ipAddress;
}

bool NetworkInterfaceDetection::supportsMulticast(const std::string& interfaceName) {
    struct ifaddrs* ifaddrs_ptr = nullptr;
    const struct ifaddrs* ifa = nullptr;
    bool hasMulticast = false;

    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_name != nullptr && interfaceName == ifa->ifa_name) {
                // Check if the interface supports multicast
                if (ifa->ifa_flags & IFF_MULTICAST) {
                    hasMulticast = true;
                    break;
                }
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }

    return hasMulticast;
}

std::vector<std::string> NetworkInterfaceDetection::getMulticastCapableInterfaces() {
    std::vector<std::string> interfaces;
    for (const Ipv4Interface& candidate : multicastIpv4Interfaces()) {
        // Skip link-local addresses (169.254.x.x)
        if (isLinkLocal(candidate.address)) continue;

        // Check if we already have this interface
        if (std::find(interfaces.begin(), interfaces.end(), candidate.name) == interfaces.end()) {
            interfaces.push_back(candidate.name);
        }
    }
    return interfaces;
}

std::string NetworkInterfaceDetection::detectPTPInterface() {
    const std::string best = bestByName(getMulticastCapableInterfaces());
    // No suitable interfaces found, return default fallback
    return best.empty() ? "en0" : best;
}

std::string NetworkInterfaceDetection::preferredPTPInterface(
    const std::vector<Ipv4Interface>& candidates) {
    std::vector<std::string> routable;
    std::vector<std::string> linkLocal;
    for (const Ipv4Interface& candidate : candidates) {
        (isLinkLocal(candidate.address) ? linkLocal : routable).push_back(candidate.name);
    }
    return bestByName(routable.empty() ? linkLocal : routable);
}

std::string NetworkInterfaceDetection::ptpStartInterface(const std::string& configured) {
    return configured.empty() ? preferredPTPInterface(multicastIpv4Interfaces()) : configured;
}

} // namespace AES67