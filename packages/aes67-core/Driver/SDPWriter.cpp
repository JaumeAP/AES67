//
// SDPWriter.cpp
//
// The half of SDPParser that writes: a session description out of an
// SDPSession, for SAP, RTSP and the IS-05 transport file. What reads one is in
// SDPParser.cpp.
//

#include "SDPParser.h"

#include "SDPFields.h"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <sstream>

namespace AES67 {

using namespace SDPFields;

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

/// RFC 4566 sec 5: a record ends with CRLF. The paragraph that follows asks
/// PARSERS to be tolerant and take a bare newline too -- which this one is,
/// in splitLines -- and that tolerance is not a licence for a writer. These
/// descriptions go out over SAP, over an RTSP DESCRIBE and as an IS-05
/// transport file, to readers nobody here wrote.
constexpr const char* kCRLF = "\r\n";

/// 0.0.0.0 stands for an interface nobody could name. No packet comes from it,
/// so a filter for it would refuse the stream it describes.
bool namesASource(const std::string& address) {
    return !address.empty() && address != "0.0.0.0";
}

} // namespace

void SDPParser::nameOwnSource(SDPSession& session) {
    if (namesASource(session.sourceAddress)) return;
    if (session.originAddress.empty()) return;
    // 224.0.0.0/4, read off the first octet by hand: this file is part of the
    // platform-free core and inet_pton would drag a socket header in. A
    // unicast destination needs no filter -- there is only one place the
    // traffic can arrive from.
    if (!isIPv4Literal(session.connectionAddress)) return;
    const int octet = std::stoi(session.connectionAddress);  // up to the first dot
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

    // Not after an IPv6 address, where the number would be a count of
    // addresses (RFC 4566 sec 5.7).
    if (session.ttl != 0 && session.connectionNetwork != "IP6") {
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
    // still accepts both.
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

} // namespace AES67
