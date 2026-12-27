//
// SDPFields.cpp
//

#include "SDPFields.h"

#include <algorithm>
#include <sstream>

namespace AES67::SDPFields {

std::vector<std::string> fieldsOf(const std::string& value) {
    std::istringstream stream(value);
    std::vector<std::string> fields;
    std::string field;
    while (stream >> field) fields.push_back(field);
    return fields;
}

std::vector<std::string> splitOn(const std::string& text, char separator) {
    std::vector<std::string> parts(1);
    for (const char c : text) {
        if (c == separator) parts.emplace_back();
        else parts.back() += c;
    }
    return parts;
}

bool allDigits(const std::string& text) {
    return !text.empty() && text.find_first_not_of("0123456789") == std::string::npos;
}

std::optional<uint64_t> parseDecimal(const std::string& text, uint64_t max) {
    if (!allDigits(text)) return std::nullopt;
    uint64_t value = 0;
    for (const char c : text) {
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (digit > max || value > (max - digit) / 10) return std::nullopt;
        value = value * 10 + digit;
    }
    return value;
}

// The three address forms, read by hand: this file is part of the
// platform-free core, and inet_pton would drag a socket header in.

bool isIPv4Literal(const std::string& text) {
    const auto octets = splitOn(text, '.');
    // A leading zero is refused with the rest: RFC 4566's grammar has none,
    // and inet_addr() would read the octet in base eight.
    return octets.size() == 4 && std::all_of(octets.begin(), octets.end(), [](const auto& o) {
        return parseDecimal(o, 255).has_value() && (o.size() == 1 || o[0] != '0');
    });
}

namespace {

bool isIPv6Literal(const std::string& text) {
    // Sixteen-bit groups on one side of a "::", or -1 for what is not groups.
    const auto countGroups = [](const std::string& side, bool last) {
        if (side.empty()) return 0;
        const auto groups = splitOn(side, ':');
        int count = 0;
        for (size_t i = 0; i < groups.size(); ++i) {
            const std::string& group = groups[i];
            if (last && i + 1 == groups.size() && isIPv4Literal(group)) {
                count += 2;
                continue;
            }
            if (group.empty() || group.size() > 4 ||
                group.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
                return -1;
            }
            ++count;
        }
        return count;
    };

    const size_t gap = text.find("::");
    if (gap == std::string::npos) return countGroups(text, true) == 8;
    const int before = countGroups(text.substr(0, gap), false);
    const int after = countGroups(text.substr(gap + 2), true);
    return before >= 0 && after >= 0 && before + after <= 7;
}

bool isHostName(const std::string& text) {
    // Four characters at least is RFC 4566's own rule for a FQDN, and it is
    // what keeps a stray "IP4" from being one.
    if (text.size() < 4 || text.size() > 255) return false;
    auto labels = splitOn(text, '.');
    if (labels.back().empty()) labels.pop_back();  // a rooted name
    // A name whose last label is a number is a broken IPv4 address.
    if (labels.empty() || allDigits(labels.back())) return false;
    return std::all_of(labels.begin(), labels.end(), [](const std::string& label) {
        // The underscore is no part of a host name and is common in them.
        return !label.empty() && label.size() <= 63 && label.front() != '-' &&
               label.back() != '-' &&
               label.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
                                       "ABCDEFGHIJKLMNOPQRSTUVWXYZ"
                                       "0123456789-_") == std::string::npos;
    });
}

} // namespace

bool isInternetAddress(const std::string& netType, const std::string& addrType,
                       const std::string& address) {
    if (netType != "IN") return false;
    if (addrType == "IP4") return isIPv4Literal(address) || isHostName(address);
    if (addrType == "IP6") return isIPv6Literal(address) || isHostName(address);
    return false;
}

std::optional<uint16_t> mediaPort(const std::string& field) {
    const auto parts = splitOn(field, '/');
    const auto port = parseDecimal(parts[0], 65535);
    if (!port || parts.size() > 2 || (parts.size() == 2 && !parseDecimal(parts[1], 65535))) {
        return std::nullopt;
    }
    return static_cast<uint16_t>(*port);
}

bool isMeaningfulSessionName(const std::string& name) {
    return name != "-" && name.find_first_not_of(' ') != std::string::npos;
}

std::string sessionLabel(const std::string& name, const std::string& address, int port) {
    return isMeaningfulSessionName(name) ? name : address + ":" + std::to_string(port);
}

} // namespace AES67::SDPFields
