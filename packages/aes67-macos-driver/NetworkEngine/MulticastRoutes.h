//
// MulticastRoutes.h
// AES67 macOS Driver
// Whether a routing table sends the groups of AES67 out of an interface.
//
#pragma once

#include <sstream>
#include <string>

namespace AES67 {

/// `table` is what `netstat -rn` prints. macOS routes multicast by its own
/// 224.0.0/4, one line for each interface; a route added for 239 alone counts as
/// well. An empty `interfaceName` takes such a route on any interface.
inline bool routesMulticast(const std::string& table, const std::string& interfaceName) {
    std::istringstream lines(table);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string destination;
        fields >> destination;
        if (destination != "224.0.0/4" && destination.rfind("239", 0) != 0) continue;
        if (interfaceName.empty()) return true;
        std::string field;
        while (fields >> field) {
            if (field == interfaceName) return true;
        }
    }
    return false;
}

} // namespace AES67
