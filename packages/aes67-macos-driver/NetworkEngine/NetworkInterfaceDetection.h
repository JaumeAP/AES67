#ifndef NETWORK_INTERFACE_DETECTION_H
#define NETWORK_INTERFACE_DETECTION_H

#include <string>
#include <vector>

namespace AES67 {

/**
 * Utility class for detecting network interfaces
 * 
 * Critical for proper AES67 operation since hardcoded interface names don't work reliably
 */
class NetworkInterfaceDetection {
public:
    /**
     * Get the primary ethernet interface
     * @return Name of the primary ethernet interface (e.g., "en0", "en1"), or empty string if not found
     */
    static std::string getPrimaryEthernetInterface();
    
    /**
     * Get all available network interfaces
     * @return Vector of interface names
     */
    static std::vector<std::string> getAllInterfaces();
    
    /**
     * Check if an interface is active (up and running)
     * @param interfaceName Name of the interface to check
     * @return true if interface is active, false otherwise
     */
    static bool isInterfaceActive(const std::string& interfaceName);
    
    /**
     * Check if an interface is an ethernet interface
     * @param interfaceName Name of the interface to check
     * @return true if interface is ethernet, false otherwise
     */
    static bool isEthernetInterface(const std::string& interfaceName);
    
    /**
     * Get the IP address of an interface
     * @param interfaceName Name of the interface
     * @return IP address as string, or empty string if not found
     */
    static std::string getInterfaceIPAddress(const std::string& interfaceName);

    /**
     * Check if an interface supports multicast
     * @param interfaceName Name of the interface to check
     * @return true if interface supports multicast, false otherwise
     */
    static bool supportsMulticast(const std::string& interfaceName);

    /**
     * Get all multicast-capable ethernet interfaces
     * @return Vector of interface names that support multicast and are active
     */
    static std::vector<std::string> getMulticastCapableInterfaces();

    /**
     * Detect the best interface for PTP/AES67 operation
     * Prefers interfaces with audio/aes67 naming, then ethernet interfaces
     * @return Name of the best interface for PTP, or empty string if none found
     */
    static std::string detectPTPInterface();

    /// An interface that could carry PTP, with its IPv4 address.
    struct Ipv4Interface {
        std::string name;
        std::string address;
    };

    /// The one of `candidates` to run PTP on: as detectPTPInterface() chooses
    /// among those with a routable address, a link-local one when there is no
    /// other, and empty when there is none.
    static std::string preferredPTPInterface(const std::vector<Ipv4Interface>& candidates);

    /// The interface for one start of a PTP port: `configured`, or when that
    /// is empty the preferred one of those there are now. Empty when there is
    /// none, so the start fails and the next one looks again.
    static std::string ptpStartInterface(const std::string& configured);
};

} // namespace AES67

#endif // NETWORK_INTERFACE_DETECTION_H