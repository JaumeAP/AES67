//
// RefclkIdentity.h
// A grandmaster's identity as a session description writes it.
//
#pragma once

#include <string>

namespace AES67 {

/// "00-1D-C1-FF-FE-12-34-56", the way RFC 7273 writes an EUI-64, from the way
/// PTPClockIdentity::toString() or a person does, "00:1d:c1:ff:fe:12:34:56".
inline std::string asRefclkIdentity(std::string identity) {
    for (char& c : identity) {
        if (c == ':') c = '-';
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
    }
    return identity;
}

} // namespace AES67
