//
// SDPFields.h
// The pieces an SDP line is made of: fields, numbers, addresses and the
// session name.
//
// Apart from SDPParser because whoever reads one line of a description on its
// own -- the SAP listener, the session directory -- has to read it the same
// way. Text in, value out: no socket header, like the rest of this core.
//

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace AES67::SDPFields {

/// The fields of an SDP value. RFC 4566 separates them with one space; a run
/// of blanks counts as one separator, so that a writer that used two has still
/// written the same fields.
std::vector<std::string> fieldsOf(const std::string& value);

/// `text` cut at every `separator`, empty parts included. Never empty itself.
std::vector<std::string> splitOn(const std::string& text, char separator);

/// Whether `text` is one or more decimal digits and nothing else.
bool allDigits(const std::string& text);

/// A decimal number no greater than `max`, or nothing: no sign, no blanks, no
/// trailing text, and never a value reduced to fit.
std::optional<uint64_t> parseDecimal(const std::string& text, uint64_t max);

bool isIPv4Literal(const std::string& text);

/// Whether <nettype> <addrtype> <address>, as c= and o= both write them, name
/// an address. "IN" with IP4 or IP6 is all RFC 4566 defines.
bool isInternetAddress(const std::string& netType, const std::string& addrType,
                       const std::string& address);

/// The first port of the second field of an m= line, <port>[/<number of ports>]
/// (RFC 4566 sec 5.14), or nothing when that is not what `field` holds.
std::optional<uint16_t> mediaPort(const std::string& field);

/// Whether a session name says which session it is. A session with no
/// meaningful name is written "s= " (RFC 4566 sec 5.3) or "s=-" (RFC 8866
/// sec 5.3), and two sessions that both have one of those are not the same.
bool isMeaningfulSessionName(const std::string& name);

/// What to call a session: its name, or "address:port" -- where its audio is --
/// when the name is not a meaningful one.
std::string sessionLabel(const std::string& name, const std::string& address, int port);

} // namespace AES67::SDPFields
