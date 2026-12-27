//
// SDPParser.cpp
// AES67 macOS Driver - Build #2
// SDP parser implementation with full Riedel Artist compatibility
//

#include "SDPParser.h"

#include "NetworkEngine/RTP/RTPHeader.h"

#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <algorithm>
#include <ctime>

namespace AES67 {

namespace {

/// Microseconds -> the decimal count of milliseconds SDP's a=ptime wants.
/// 1000 -> "1", 125 -> "0.125", 333 -> "0.333". Trailing zeros trimmed so
/// the common case stays the plain "1" every other implementation writes.
std::string formatPTimeMs(uint32_t ptimeUs) {
    char buf[32];
    (void)std::snprintf(buf, sizeof(buf), "%.3f", static_cast<double>(ptimeUs) / 1000.0);
    std::string out(buf);
    if (out.find('.') != std::string::npos) {
        out.erase(out.find_last_not_of('0') + 1);
        if (!out.empty() && out.back() == '.') out.pop_back();
    }
    return out;
}

/// 0.0.0.0 stands for an interface nobody could name. No packet comes from it,
/// so a filter for it would refuse the stream it describes.
bool namesASource(const std::string& address) {
    return !address.empty() && address != "0.0.0.0";
}

} // namespace


// ============================================================================
// Validation
// ============================================================================

bool SDPSession::isValid() const {
    return getValidationErrors().empty();
}

std::vector<std::string> SDPSession::getValidationErrors() const {
    std::vector<std::string> errors;

    if (sessionName.empty()) {
        errors.emplace_back("Session name (s=) is required");
    }

    if (connectionAddress.empty()) {
        errors.emplace_back("Connection address (c=) is required");
    }

    if (port == 0) {
        errors.emplace_back("Port must be non-zero");
    }

    if (encoding != "L16" && encoding != "L24" && encoding != "AM824") {
        errors.push_back("Invalid encoding: " + encoding);
    }

    if (sampleRate == 0) {
        errors.emplace_back("Sample rate must be non-zero");
    }

    if (numChannels == 0) {
        errors.emplace_back("Channel count must be non-zero");
    }

    return errors;
}

// ============================================================================
// Parsing
// ============================================================================

std::optional<SDPSession> SDPParser::parseFile(const std::string& filepath) {
    std::ifstream file(filepath);
    if (!file.is_open()) {
        return std::nullopt;
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    return parseString(buffer.str());
}

std::optional<SDPSession> SDPParser::parseString(const std::string& sdp) {
    SDPSession session;
    auto lines = splitLines(sdp);

    for (const auto& line : lines) {
        if (line.empty() || line[0] == '#') {
            continue;  // Skip empty lines and comments
        }

        if (line.size() < 2 || line[1] != '=') {
            continue;  // Invalid line format
        }

        char type = line[0];
        std::string value = line.substr(2);

        switch (type) {
            case 'v':  // Version. RFC 4566 defines one, and it is 0.
                // Read and discarded until now, so a session announcing any
                // other version was taken and parsed as if it were SDP this
                // parser understands. Whatever a v=1 turns out to mean, the
                // lines under it are not this format, and reading them as
                // though they were is worse than refusing the session.
                if (trim(value) != "0") {
                    return std::nullopt;
                }
                break;

            case 'o':  // Origin
                if (!parseOriginLine(value, session)) {
                    return std::nullopt;
                }
                break;

            case 's':  // Session name
                session.sessionName = trim(value);
                break;

            case 'i':  // Session information
                session.sessionInfo = trim(value);
                break;

            case 'c':  // Connection
                if (!parseConnectionLine(value, session)) {
                    return std::nullopt;
                }
                break;

            case 't':  // Timing
                if (!parseTimingLine(value, session)) {
                    return std::nullopt;
                }
                break;

            case 'm':  // Media
                if (!parseMediaLine(value, session)) {
                    return std::nullopt;
                }
                break;

            case 'a':  // Attribute
                if (!parseAttributeLine(value, session)) {
                    return std::nullopt;
                }
                break;

            default:
                // Unknown line type, ignore
                break;
        }
    }

    // Validate parsed session
    if (!session.isValid()) {
        return std::nullopt;
    }

    return session;
}

namespace {

/// Parses a PTP domain number, returning `fallback` when the text is not one.
///
/// Exists so the two call sites below do not each need a try/catch whose
/// handler is empty -- an empty catch reads as "we did not think about it",
/// and here the intent is specific: keep the default and carry on parsing.
int parseDomainOr(const std::string& text, int fallback) {
    try {
        return std::stoi(text);
    } catch (const std::exception&) {
        return fallback;
    }
}

}  // namespace

bool SDPParser::parseOriginLine(const std::string& line, SDPSession& session) {
    // Format: o=<username> <sess-id> <sess-version> <nettype> <addrtype> <unicast-address>
    auto parts = splitString(line, ' ');
    if (parts.size() < 6) {
        return false;
    }

    session.originUsername = parts[0];

    try {
        session.sessionID = std::stoull(parts[1]);
        session.sessionVersion = std::stoull(parts[2]);
    } catch (...) {
        return false;
    }

    session.originNetworkType = parts[3];
    session.originAddressType = parts[4];
    session.originAddress = parts[5];

    return true;
}

bool SDPParser::parseConnectionLine(const std::string& line, SDPSession& session) {
    // Format: c=<nettype> <addrtype> <connection-address>
    // Example: c=IN IP4 239.69.83.171/32
    auto parts = splitString(line, ' ');
    if (parts.size() < 3) {
        return false;
    }

    session.connectionType = parts[0];
    session.connectionNetwork = parts[1];

    const std::string& addrPart = parts[2];

    // Handle multicast with TTL: address/ttl
    auto slashPos = addrPart.find('/');
    if (slashPos != std::string::npos) {
        session.connectionAddress = addrPart.substr(0, slashPos);
        try {
            session.ttl = std::stoi(addrPart.substr(slashPos + 1));
        } catch (...) {
            session.ttl = 32;  // Default TTL
        }
    } else {
        session.connectionAddress = addrPart;
    }

    return true;
}

bool SDPParser::parseTimingLine(const std::string& line, SDPSession& session) {
    // Format: t=<start-time> <stop-time>
    auto parts = splitString(line, ' ');
    if (parts.size() < 2) {
        return false;
    }

    try {
        session.timeStart = std::stoull(parts[0]);
        session.timeStop = std::stoull(parts[1]);
    } catch (...) {
        return false;
    }

    return true;
}

bool SDPParser::parseMediaLine(const std::string& line, SDPSession& session) {
    // Format: m=<media> <port> <proto> <fmt> ...
    // Example: m=audio 5004 RTP/AVP 96
    auto parts = splitString(line, ' ');
    if (parts.size() < 4) {
        return false;
    }

    session.mediaType = parts[0];

    // Both of these narrow -- port into uint16_t, payloadType into uint8_t --
    // and an unchecked assignment is a silent reduction modulo the width:
    // "m=audio 70000" became port 4464 and a payload type of 353 became 97.
    // A description this cannot represent is one this does not accept.
    try {
        const int port = std::stoi(parts[1]);
        if (port < 0 || port > 65535) return false;
        session.port = static_cast<uint16_t>(port);
    } catch (...) {
        return false;
    }

    session.transport = parts[2];

    try {
        const int payloadType = std::stoi(parts[3]);
        if (payloadType < 0 || payloadType > 127) return false; // RFC 3550 sec 5.1
        session.payloadType = static_cast<uint8_t>(payloadType);
    } catch (...) {
        return false;
    }

    return true;
}

bool SDPParser::parseAttributeLine(const std::string& line, SDPSession& session) {
    // Format: a=<attribute> or a=<attribute>:<value>
    auto colonPos = line.find(':');
    std::string attribute, value;

    if (colonPos != std::string::npos) {
        attribute = line.substr(0, colonPos);
        value = line.substr(colonPos + 1);
    } else {
        attribute = line;
    }

    // Parse specific attributes
    if (attribute == "rtpmap") {
        return parseRTPMapAttribute(value, session);
    } else if (attribute == "ptime") {
        return parsePTimeAttribute(value, session);
    } else if (attribute == "framecount") {
        return parseFrameCountAttribute(value, session);
    } else if (attribute == "source-filter") {
        return parseSourceFilterAttribute(value, session);
    } else if (attribute == "ts-refclk") {
        return parsePTPRefClockAttribute(value, session);
    } else if (attribute == "mediaclk") {
        return parseMediaClockAttribute(value, session);
    } else if (attribute == "recvonly" || attribute == "sendonly" ||
               attribute == "sendrecv" || attribute == "inactive") {
        session.direction = attribute;
        return true;
    } else {
        // Store unknown attributes
        session.customAttributes[attribute] = value;
        return true;
    }
}

bool SDPParser::parseRTPMapAttribute(const std::string& value, SDPSession& session) {
    // Format: <payload type> <encoding name>/<clock rate>/<encoding params>
    // Example: 96 L24/48000/2
    auto parts = splitString(value, ' ');
    if (parts.size() < 2) {
        return false;
    }

    auto formatParts = splitString(parts[1], '/');
    if (formatParts.size() < 2) {
        return false;
    }

    // The whole line is validated first, and only then does it get to say
    // whether it applies here: a malformed record fails the description
    // whatever format it describes.
    int linePayloadType = 0;
    uint32_t sampleRate = 0;
    uint16_t numChannels = session.numChannels;
    try {
        linePayloadType = std::stoi(parts[0]);
        sampleRate = static_cast<uint32_t>(std::stoul(formatParts[1]));
        if (formatParts.size() >= 3) {
            // Narrows into uint16_t, and a channel count of 0 or one that does
            // not fit is not a stream anything here can carry.
            const long channels = std::stol(formatParts[2]);
            if (channels < 1 || channels > 65535) return false;
            numChannels = static_cast<uint16_t>(channels);
        }
    } catch (...) {
        return false;
    }

    // parts[0] is the payload type this line describes, and it used to be
    // split out and then dropped. A description may legally offer several
    // formats -- "m=audio 5004 RTP/AVP 96" with an a=rtpmap for 96 and another
    // for 97 -- and taking every line left the LAST one winning regardless of
    // which format the m= line selected: the right payload type with the wrong
    // encoding and channel count, so the receiver accepted the real traffic
    // and decoded it at the wrong width and stride. Noise, with nothing
    // reported. A line for a format this session did not select is well formed
    // and simply not ours.
    //
    // m= is parsed before its attributes (parse() walks the description in
    // order and a=rtpmap belongs to the media section above it), so
    // session.payloadType is the selected format by the time this runs.
    if (linePayloadType != static_cast<int>(session.payloadType)) return true;

    session.encoding = formatParts[0];
    session.sampleRate = sampleRate;
    session.numChannels = numChannels;

    return true;
}

bool SDPParser::parsePTimeAttribute(const std::string& value, SDPSession& session) {
    // a=ptime is a decimal count of MILLISECONDS ("1", "0.125", "0.25").
    // Parsed with stod, not stoul: stoul("0.125") yields 0, which is how
    // every sub-millisecond packet time — including ST 2110-30 Levels B
    // and C at 125 us — used to be silently discarded here.
    try {
        const double ms = std::stod(value);
        if (!(ms > 0.0) || ms > 1000.0) {
            return false; // Zero, negative, NaN, or absurdly long
        }
        // std::lround, not an int cast of (x + 0.5): the guard above rules out
        // negatives today, and the cast is correct while it does, but it is
        // correct by accident. lround says what is meant.
        session.ptimeUs = static_cast<uint32_t>(std::lround(ms * 1000.0));
        return true;
    } catch (...) {
        return false;
    }
}

bool SDPParser::parseFrameCountAttribute(const std::string& value, SDPSession& session) {
    try {
        session.framecount = std::stoul(value);
        return true;
    } catch (...) {
        return false;
    }
}

std::optional<SDPSourceFilter> SDPSourceFilter::parse(const std::string& value) {
    // Format: <incl|excl> IN <address-types> <dst-address> <src-list>
    // Example: incl IN IP4 239.69.83.171 192.168.1.100
    // Read token by token, so that the space writers often leave after the
    // colon ("a=source-filter: incl ...") shifts nothing.
    std::istringstream tokens(value);
    std::string mode, netType;
    SDPSourceFilter filter;
    if (!(tokens >> mode >> netType >> filter.addressTypes >> filter.destination)) {
        return std::nullopt;
    }

    // The literals of the grammar are case-insensitive (RFC 5234 sec 2.3)
    std::transform(mode.begin(), mode.end(), mode.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (mode == "excl") {
        filter.exclude = true;
    } else if (mode != "incl") {
        return std::nullopt;
    }

    std::string source;
    while (tokens >> source) filter.sources.push_back(source);
    if (filter.sources.empty()) return std::nullopt;
    return filter;
}

std::string SDPSourceFilter::toString() const {
    std::string out = exclude ? "excl IN " : "incl IN ";
    out += addressTypes;
    out += ' ';
    out += destination;
    for (const std::string& source : sources) {
        out += ' ';
        out += source;
    }
    return out;
}

void SDPSession::setDestination(const std::string& address) {
    for (SDPSourceFilter& filter : sourceFilters) {
        if (filter.destination == connectionAddress) filter.destination = address;
    }
    connectionAddress = address;
}

void SDPSession::hearOnly(const std::string& source) {
    sourceAddress = source;
    sourceFilters.clear();
    if (source.empty()) return;
    SDPSourceFilter filter;
    filter.destination = connectionAddress;
    filter.sources = {source};
    sourceFilters.push_back(filter);
}

bool SDPParser::parseSourceFilterAttribute(const std::string& value, SDPSession& session) {
    const auto filter = SDPSourceFilter::parse(value);
    if (!filter) return false;

    // Only incl names a source; excl lists who is not to be heard.
    if (!filter->exclude) session.sourceAddress = filter->sources.front();
    session.sourceFilters.push_back(*filter);
    return true;
}

bool SDPParser::parsePTPRefClockAttribute(const std::string& value, SDPSession& session) {
    // RFC 7273 traceable form: ptp=IEEE1588-2008:traceable — the source's
    // grandmaster is locked to a traceable primary reference (e.g. GPS) and
    // pins no specific gmid/domain, so the receiver must not lock to an
    // identity that is allowed to change.
    if (value.find("traceable") != std::string::npos) {
        session.ptpTraceable = true;
        session.ptpMasterMAC.clear();
        return true;
    }

    // Two grandmaster forms exist in the wild:
    //   ptp=IEEE1588-2008:<gmid>:<domain>            (RFC 7273's example, bare
    //                                                 number — what Dante,
    //                                                 RAVENNA, ST 2110 and the
    //                                                 AES67 Linux daemon emit,
    //                                                 and what generate() writes)
    //   ptp=IEEE1588-2008:<gmid>:domain-nmbr=<n>     (RFC 7273's ABNF, which
    //                                                 some tools follow)
    // and the domain may be absent entirely. Accept all of them. The gmid is
    // an EUI-64, usually hyphen-separated; the field separator is ':'.
    const std::string prefix = "ptp=IEEE1588-2008:";
    const size_t at = value.find(prefix);
    if (at != std::string::npos) {
        std::string rest = value.substr(at + prefix.size());
        // Trim trailing whitespace.
        while (!rest.empty() && (rest.back() == ' ' || rest.back() == '\r' ||
                                 rest.back() == '\n' || rest.back() == '\t')) {
            rest.pop_back();
        }
        const size_t nmbr = rest.find(":domain-nmbr=");
        if (nmbr != std::string::npos) {
            session.ptpMasterMAC = rest.substr(0, nmbr);
            // A malformed domain number leaves the field at its default rather
            // than failing the whole description: a receiver can still open the
            // stream, it just does not know which PTP domain to expect. Stated
            // rather than swallowed, which is what an empty catch does.
            session.ptpDomain = parseDomainOr(rest.substr(nmbr + 13), session.ptpDomain);
            return true;
        }
        // Otherwise a trailing ":<digits>" is the bare domain number.
        const size_t lastColon = rest.rfind(':');
        if (lastColon != std::string::npos && lastColon + 1 < rest.size()) {
            const std::string tail = rest.substr(lastColon + 1);
            const bool allDigits = !tail.empty() &&
                tail.find_first_not_of("0123456789") == std::string::npos;
            if (allDigits) {
                session.ptpMasterMAC = rest.substr(0, lastColon);
                session.ptpDomain = parseDomainOr(tail, session.ptpDomain);
                return true;
            }
        }
        // gmid only, no domain — keep the gmid, leave the domain default.
        session.ptpMasterMAC = rest;
        return true;
    }

    // Unrecognized ts-refclk variant: it is informational, so never reject the
    // whole SDP over it — an interop mismatch here must not drop a valid stream.
    return true;
}

bool SDPParser::parseMediaClockAttribute(const std::string& value, SDPSession& session) {
    session.mediaClockType = value;
    return true;
}

// ============================================================================
// Generation
// ============================================================================

namespace {
/// RFC 4566 sec 5: a record ends with CRLF. The paragraph that follows asks
/// PARSERS to be tolerant and take a bare newline too -- which this one is,
/// in splitLines -- and that tolerance is not a licence for a writer. These
/// descriptions go out over SAP, over an RTSP DESCRIBE and as an IS-05
/// transport file, to readers nobody here wrote.
constexpr const char* kCRLF = "\r\n";
}  // namespace

void SDPParser::nameOwnSource(SDPSession& session) {
    if (namesASource(session.sourceAddress)) return;
    if (session.originAddress.empty()) return;
    // 224.0.0.0/4, read off the first octet by hand: this file is part of the
    // platform-free core and inet_pton would drag a socket header in. A
    // unicast destination needs no filter -- there is only one place the
    // traffic can arrive from.
    const size_t dot = session.connectionAddress.find('.');
    if (dot == std::string::npos || dot == 0) return;
    const std::string first = session.connectionAddress.substr(0, dot);
    if (first.find_first_not_of("0123456789") != std::string::npos) return;
    const int octet = std::stoi(first);
    if (octet < 224 || octet > 239) return;
    session.sourceAddress = session.originAddress;
}

std::string SDPParser::generate(const SDPSession& session) {
    std::ostringstream sdp;

    // Version
    sdp << "v=0" << kCRLF;

    // Origin
    sdp << generateOriginLine(session) << kCRLF;

    // Session name and info
    sdp << "s=" << session.sessionName << kCRLF;
    if (!session.sessionInfo.empty()) {
        sdp << "i=" << session.sessionInfo << kCRLF;
    }

    // Connection
    sdp << generateConnectionLine(session) << kCRLF;

    // Timing
    sdp << "t=" << session.timeStart << " " << session.timeStop << kCRLF;

    // Media
    sdp << generateMediaLine(session) << kCRLF;

    // And the connection again, inside the media description. RFC 4566 sec 5.7
    // allows both -- a session-level line and a per-media one that overrides it
    // for that medium -- and readers are split on which they look at: the AMWA
    // IS-05 test suite reads only the media section and treats a description
    // without one there as malformed, while most AES67 gear reads the session
    // level. The same address written twice satisfies both, and says the same
    // thing either way round.
    sdp << generateConnectionLine(session) << kCRLF;

    // Attributes
    auto attributes = generateAttributes(session);
    for (const auto& attr : attributes) {
        sdp << attr << kCRLF;
    }

    return sdp.str();
}

std::string SDPParser::generateReceived(SDPSession session) {
    session.sourceAddress.clear();
    return generate(session);
}

std::string SDPParser::generateOriginLine(const SDPSession& session) {
    std::ostringstream line;

    uint64_t sessId = session.sessionID;
    if (sessId == 0) {
        sessId = static_cast<uint64_t>(std::time(nullptr));
    }

    line << "o=" << session.originUsername
         << " " << sessId
         << " " << session.sessionVersion
         << " " << session.originNetworkType
         << " " << session.originAddressType
         << " " << session.originAddress;

    return line.str();
}

std::string SDPParser::generateConnectionLine(const SDPSession& session) {
    std::ostringstream line;
    line << "c=" << session.connectionType
         << " " << session.connectionNetwork
         << " " << session.connectionAddress;

    if (session.ttl != 0) {
        line << "/" << static_cast<int>(session.ttl);
    }

    return line.str();
}

std::string SDPParser::generateMediaLine(const SDPSession& session) {
    std::ostringstream line;
    line << "m=" << session.mediaType
         << " " << session.port
         << " " << session.transport
         << " " << static_cast<int>(session.payloadType);
    return line.str();
}

std::vector<std::string> SDPParser::generateAttributes(const SDPSession& session) {
    std::vector<std::string> attributes;

    // rtpmap
    std::ostringstream rtpmap;
    rtpmap << "a=rtpmap:" << static_cast<int>(session.payloadType)
           << " " << session.encoding
           << "/" << session.sampleRate
           << "/" << session.numChannels;
    attributes.push_back(rtpmap.str());

    // ptime
    attributes.push_back("a=ptime:" + formatPTimeMs(session.ptimeUs));

    // framecount — only when we actually have one; 0 means "derive from
    // ptime", and emitting "a=framecount:0" would be a malformed line.
    if (session.framecount > 0) {
        attributes.push_back("a=framecount:" + std::to_string(session.framecount));
    }

    // direction
    attributes.push_back("a=" + session.direction);

    // source-filter: the ones this session was described with, whole, and one
    // for sourceAddress when none of them names it. A filter for some other
    // destination says nothing about the one connection written here.
    bool sourceNamed = false;
    for (const SDPSourceFilter& filter : session.sourceFilters) {
        if (!filter.appliesTo(session.connectionAddress)) continue;
        attributes.push_back("a=source-filter: " + filter.toString());
        sourceNamed = sourceNamed ||
            (!filter.exclude && std::find(filter.sources.begin(), filter.sources.end(),
                                          session.sourceAddress) != filter.sources.end());
    }
    if (namesASource(session.sourceAddress) && !sourceNamed) {
        SDPSourceFilter own;
        own.destination = session.connectionAddress;
        own.sources = {session.sourceAddress};
        attributes.push_back("a=source-filter: " + own.toString());
    }

    // PTP reference clock. The traceable form omits gmid and domain (RFC
    // 7273) and takes precedence over a named grandmaster.
    //
    // The domain goes out as a bare number -- ":0" -- and not as RFC 7273's
    // ABNF "domain-nmbr=0". The bare form is the RFC's own example, AES67's
    // example, what ST 2110-10 requires, and what Dante, RAVENNA and the
    // AES67 Linux daemon all write; Dante Controller reads the field with
    // Integer.parseInt and takes nothing else (DanteInteropSim). The parser
    // above still accepts both.
    if (session.ptpTraceable) {
        attributes.emplace_back("a=ts-refclk:ptp=IEEE1588-2008:traceable");
    } else if (session.ptpDomain >= 0 && !session.ptpMasterMAC.empty()) {
        std::ostringstream ptpRefclk;
        ptpRefclk << "a=ts-refclk:ptp=IEEE1588-2008:"
                  << session.ptpMasterMAC
                  << ":" << session.ptpDomain;
        attributes.push_back(ptpRefclk.str());
    }

    // Clock domain. RAVENNA's attribute, and what the AES67 Linux daemon
    // writes next to ts-refclk (session_manager.cpp): the PTPv2 domain the
    // stream is clocked on, stated where a receiver reads the clock rather
    // than only inside ts-refclk's traceable form, which pins no domain at
    // all. Skipped when the session was parsed from an SDP that already
    // carried the attribute -- it is in customAttributes then, and writing it
    // here as well would double the line.
    if (session.ptpDomain >= 0
        && session.customAttributes.find("clock-domain") == session.customAttributes.end()) {
        attributes.push_back("a=clock-domain:PTPv2 " + std::to_string(session.ptpDomain));
    }

    // Media clock
    if (!session.mediaClockType.empty()) {
        attributes.push_back("a=mediaclk:" + session.mediaClockType);
    }

    // Custom attributes
    for (const auto& [key, value] : session.customAttributes) {
        if (value.empty()) {
            attributes.push_back("a=" + key);
        } else {
            std::string attribute = "a=";
            attribute += key;
            attribute += ':';
            attribute += value;
            attributes.push_back(std::move(attribute));
        }
    }

    return attributes;
}

bool SDPParser::writeFile(const SDPSession& session, const std::string& filepath) {
    std::ofstream file(filepath);
    if (!file.is_open()) {
        return false;
    }

    file << generate(session);
    return true;
}

// ============================================================================
// Validation
// ============================================================================

bool SDPParser::validate(const SDPSession& session, std::vector<std::string>* errors) {
    auto validationErrors = session.getValidationErrors();

    if (errors) {
        *errors = validationErrors;
    }

    return validationErrors.empty();
}

// ============================================================================
// Convenience Functions
// ============================================================================

SDPSession SDPParser::createDefaultTxSession(
    const std::string& name,
    const std::string& sourceIP,
    const std::string& multicastIP,
    uint16_t port,
    uint16_t numChannels,
    uint32_t sampleRate,
    const std::string& encoding
) {
    SDPSession session;

    session.sessionName = name;
    session.sessionInfo = "AES67 Stream";
    session.sessionID = static_cast<uint64_t>(std::time(nullptr));
    session.sessionVersion = 0;

    session.originUsername = "-";
    session.originAddress = sourceIP;
    session.originAddressType = "IP4";
    session.originNetworkType = "IN";

    session.connectionAddress = multicastIP;
    session.connectionType = "IN";
    session.connectionNetwork = "IP4";
    session.ttl = 32;

    session.timeStart = 0;
    session.timeStop = 0;

    session.mediaType = "audio";
    session.port = port;
    session.transport = "RTP/AVP";
    session.payloadType = RTP::payloadTypeFor(encoding);

    session.encoding = encoding;
    session.sampleRate = sampleRate;
    session.numChannels = numChannels;

    // Calculate ptime and framecount
    session.ptimeUs = 1000;  // 1 ms packets
    session.framecount = sampleRate / 1000;  // Samples per 1ms

    session.sourceAddress = sourceIP;
    session.direction = "sendonly";

    session.ptpDomain = 0;
    session.mediaClockType = "direct=0";

    return session;
}

StreamInfo SDPParser::toStreamInfo(const SDPSession& session) {
    StreamInfo info;

    info.id = StreamID::generate();
    info.name = session.sessionName;
    info.description = session.sessionInfo;

    // Network
    info.source.ip = session.sourceAddress;
    info.source.port = 0;  // Not in SDP

    info.multicast.ip = session.connectionAddress;
    info.multicast.port = session.port;
    info.multicast.ttl = session.ttl;

    // Audio format
    if (session.encoding == "L16") {
        info.encoding = AudioEncoding::L16;
    } else if (session.encoding == "L24") {
        info.encoding = AudioEncoding::L24;
    } else {
        info.encoding = AudioEncoding::Unknown;
    }

    info.sampleRate = session.sampleRate;
    info.numChannels = session.numChannels;
    info.payloadType = session.payloadType;

    // Timing
    info.ptime = session.ptimeUs;  // StreamInfo::ptime is microseconds too
    info.framecount = session.framecount;

    // PTP
    info.ptp.domain = session.ptpDomain;
    info.ptp.masterMAC = session.ptpMasterMAC;
    info.ptp.enabled = (session.ptpDomain >= 0);

    return info;
}

SDPSession SDPParser::fromStreamInfo(const StreamInfo& info) {
    SDPSession session;

    session.sessionName = info.name;
    session.sessionInfo = info.description;
    session.sessionID = static_cast<uint64_t>(std::time(nullptr));

    session.originAddress = info.source.ip;
    session.connectionAddress = info.multicast.ip;
    session.port = info.multicast.port;
    session.ttl = info.multicast.ttl;

    switch (info.encoding) {
        case AudioEncoding::L16:
            session.encoding = "L16";
            break;
        case AudioEncoding::L24:
            session.encoding = "L24";
            break;
        default:
            session.encoding = "L24";
    }

    session.sampleRate = info.sampleRate;
    session.numChannels = info.numChannels;
    session.payloadType = info.payloadType;

    session.ptimeUs = info.ptime;  // both microseconds
    session.framecount = info.framecount;

    session.sourceAddress = info.source.ip;

    session.ptpDomain = info.ptp.domain;
    session.ptpMasterMAC = info.ptp.masterMAC;

    return session;
}

// ============================================================================
// Utility Functions
// ============================================================================

std::vector<std::string> SDPParser::splitLines(const std::string& text) {
    std::vector<std::string> lines;
    std::istringstream stream(text);
    std::string line;

    while (std::getline(stream, line)) {
        // Remove \r if present (Windows line endings)
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }

    return lines;
}

std::vector<std::string> SDPParser::splitString(const std::string& str, char delimiter) {
    std::vector<std::string> parts;
    std::istringstream stream(str);
    std::string part;

    while (std::getline(stream, part, delimiter)) {
        parts.push_back(trim(part));
    }

    return parts;
}

std::string SDPParser::trim(const std::string& str) {
    const char* whitespace = " \t\n\r\f\v";
    size_t start = str.find_first_not_of(whitespace);
    if (start == std::string::npos) {
        return "";
    }
    size_t end = str.find_last_not_of(whitespace);
    return str.substr(start, end - start + 1);
}


} // namespace AES67
