//
// SapPacket.h
// AES67 macOS Driver - test support
//
#pragma once

#include <cstdint>
#include <string>

namespace AES67 {
namespace TestSupport {

/// A SAP packet as RFC 2974 sec 3 lays it out: the flags, no authentication
/// data, the message id hash, 127.0.0.1 as its source, and the description. A
/// deletion may do without one.
inline std::string sapPacket(uint8_t hash, const std::string& description, bool deletion = false) {
    return std::string{deletion ? '\x24' : '\x20', '\0', '\0', static_cast<char>(hash),
                       '\x7F', '\0', '\0', '\x01'} + description;
}

} // namespace TestSupport
} // namespace AES67
