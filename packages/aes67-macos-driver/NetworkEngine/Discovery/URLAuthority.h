//
// URLAuthority.h
// AES67 macOS Driver
//
// The host[:port] of a URL, read once for every client here that takes one.
// A URL reaches them from a settings file or a controller, and this runs
// inside coreaudiod: nothing below throws.
//
#pragma once

#include "Driver/SDPFields.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace AES67 {

/// Splits `authority` into its host and its port, `defaultPort` when it names
/// none. The port is digits and nothing else (RFC 3986 sec 3.2.3), from 1 to
/// 65535, and the host has no blank and no control character in it (sec
/// 3.2.2). False, with `host` and `port` as they were, for anything else and
/// for no host at all.
inline bool splitAuthority(const std::string& authority, uint16_t defaultPort,
                           std::string& host, uint16_t& port) {
    const size_t colon = authority.find(':');
    if (authority.empty() || colon == 0) return false;
    if (std::any_of(authority.begin(), authority.end(), [](char c) {
            const unsigned char byte = static_cast<unsigned char>(c);
            return byte <= 0x20 || byte == 0x7F;
        })) {
        return false;
    }

    uint16_t parsed = defaultPort;
    if (colon != std::string::npos) {
        const auto stated = SDPFields::parseDecimal(authority.substr(colon + 1), 65535);
        if (!stated || *stated == 0) return false;
        parsed = static_cast<uint16_t>(*stated);
    }
    host = authority.substr(0, colon);
    port = parsed;
    return true;
}

} // namespace AES67
