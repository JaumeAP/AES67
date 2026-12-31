//
// SDPParser.h
// AES67 macOS Driver - Build #1
// SDP (Session Description Protocol) parser with Riedel Artist compatibility
//

#pragma once

#include "../Shared/Types.h"
#include "SDPFields.h"
#include <string>
#include <vector>
#include <optional>
#include <map>

namespace AES67 {

//
// Source filter (a=source-filter, RFC 4570)
//
// Which senders a destination address is to be taken from: only those listed
// (incl), or all but those (excl).
//
struct SDPSourceFilter {
    bool exclude{false};                // excl rather than incl
    std::string addressTypes{"IP4"};    // IP4, IP6, or * for names
    std::string destination;            // the c= address it is about, or *
    std::vector<std::string> sources;

    /// The value of the attribute, with or without the space most writers put
    /// after its colon. Nothing when it is not a complete filter.
    static std::optional<SDPSourceFilter> parse(const std::string& value);

    /// The same value again, "incl IN IP4 239.69.83.171 192.168.1.100".
    std::string toString() const;

    /// Whether it says anything about a stream sent to this address.
    bool appliesTo(const std::string& connectionAddress) const {
        return destination == "*" || destination == connectionAddress;
    }

    bool operator==(const SDPSourceFilter&) const = default;
};

/// Whether an address says who sends. 0.0.0.0 stands for an interface nobody
/// could name: no packet comes from it, so a filter for it would refuse the
/// stream it describes.
inline bool namesASource(const std::string& address) {
    return !address.empty() && address != "0.0.0.0";
}

//
// SDP Session
//
// Represents a complete SDP session description for an AES67 audio stream
// Compatible with Riedel Artist SDP format
//
struct SDPSession {
    // Session-level information
    std::string sessionName;        // s=
    std::string sessionInfo;        // i=
    uint64_t sessionID{0};          // o= (session ID)
    uint64_t sessionVersion{0};     // o= (version)

    // Origin
    // o=<username> <sess-id> <sess-version> <nettype> <addrtype> <unicast-address>
    // (RFC 4566 §5.2). The two type fields used to default the other way
    // round -- nettype "IP4", addrtype "IN" -- which the parser never showed,
    // since it fills both from the line it reads, and every generated session
    // that was not first parsed went out as "o=- 1 1 IP4 IN ". Dante Controller
    // keys a flow on this line's address and session id (RtpFlowIdentity).
    std::string originUsername{"-"};       // o= (username, usually "-")
    std::string originAddress;             // o= (unicast address)
    std::string originNetworkType{"IN"};   // o= <nettype>, "IN"
    std::string originAddressType{"IP4"};  // o= <addrtype>, "IP4"

    // Connection (c=)
    std::string connectionAddress;   // Usually multicast IP
    std::string connectionType{"IN"};
    std::string connectionNetwork{"IP4"};
    static constexpr uint8_t kDefaultTtl{32};
    uint8_t ttl{kDefaultTtl};       // TTL for multicast

    // Timing (t=)
    uint64_t timeStart{0};          // Usually 0 (permanent session)
    uint64_t timeStop{0};           // Usually 0 (permanent session)

    // Media (m=)
    std::string mediaType{"audio"};
    uint16_t port{5004};
    std::string transport{"RTP/AVP"};
    // Dynamic payload type. The default pairs with the default encoding
    // below (L24); RTP::payloadTypeFor() is what keeps the two in step
    // wherever a session is built rather than parsed.
    uint8_t payloadType{97};

    // Audio format (a=rtpmap)
    std::string encoding{"L24"};    // L16, L24, or AM824
    uint32_t sampleRate{48000};
    uint16_t numChannels{2};

    // Packet timing (a=ptime, a=framecount)
    //
    // Microseconds, not milliseconds: SDP's a=ptime is a DECIMAL number of
    // milliseconds, and the values that matter below 1 ms are real —
    // ST 2110-30 Levels B and C are 125 us. Holding this as integer
    // milliseconds silently truncated "a=ptime:0.125" to zero.
    uint32_t ptimeUs{1000};         // Packet time in MICROSECONDS
    // Samples per packet (a=framecount, a RAVENNA extension). 0 = not
    // specified in the SDP, in which case packet size is derived from
    // ptimeUs. A nonzero default here would mask a sub-millisecond a=ptime
    // that came without a framecount — see RTPTransmitter/RTPReceiver.
    uint32_t framecount{0};          // 0 = derive from ptime

    // Source filter (a=source-filter)
    //
    // sourceAddress names a source, and is filled from more than a filter: a
    // session this host originates, a stream description, a saved file. A
    // receiver must not drop packets on its account, so what it filters by is
    // the list below. That is filled by a=source-filter lines, by a saved file
    // that kept them, and by hearOnly(), for a source a controller chose.
    std::string sourceAddress;      // Unicast source IP, the first an incl list names
    std::vector<SDPSourceFilter> sourceFilters;

    // PTP timing (a=ts-refclk, a=mediaclk)
    int ptpDomain{0};               // -1 = no PTP
    bool ptpDomainByRefclk{false};  // while parsing: a=ts-refclk stated the domain
    std::string ptpMasterMAC;       // PTP grandmaster MAC address
    bool ptpTraceable{false};        // a=ts-refclk:ptp=IEEE1588-2008:traceable
                                    // (grandmaster locked to a traceable primary
                                    // reference, e.g. GPS); per RFC 7273 no
                                    // gmid/domain is pinned. Mutually exclusive
                                    // with a named ptpMasterMAC.
    std::string mediaClockType{"direct=0"};  // Media clock reference

    // Per-source DSCP override for THIS transmit stream. -1 (default) = use
    // the active profile's recommendedDscp. Driver-side transmit property,
    // not an SDP attribute (DSCP is a network egress marking, absent from
    // RFC 4566), so it is neither parsed from nor written to the wire SDP;
    // it lets one stream be marked differently from the profile default.
    int dscp{-1};

    // Two things about a stream this host receives that are not in the wire
    // SDP either, and that a saved file keeps (NetworkEngine/SinkFollow.h).
    //
    // The s= of the sender it is taken from, when the stream goes by another
    // name here, and whether a controller said which source to take it from.
    std::optional<std::string> senderName;
    bool sourceChosen{false};

    // Additional attributes
    std::string direction{"recvonly"};  // sendonly, recvonly, sendrecv, inactive
    std::map<std::string, std::string> customAttributes;

    /// Moves the stream to another destination address, and the source filters
    /// that were about the old one with it.
    void setDestination(const std::string& address);

    /// Takes the stream from this source alone, or from any when it is empty,
    /// whatever its filters said before.
    void hearOnly(const std::string& source);

    /// Whether the other describes the same sender, taken from the same
    /// sources. That is what a source a controller chose is known by when a
    /// description comes back, since none can say that it was chosen.
    bool sameSourceAs(const SDPSession& other) const {
        return originAddress == other.originAddress && sourceFilters == other.sourceFilters;
    }

    /// Whether the name says which session this is. sessionName keeps the one
    /// space of "s= " as received; see SDPFields::isMeaningfulSessionName().
    bool isNamed() const { return SDPFields::isMeaningfulSessionName(sessionName); }

    /// What to call the session: its name, or where it is sent when it has none.
    std::string label() const {
        return SDPFields::sessionLabel(sessionName, connectionAddress, port);
    }

    // Validation
    bool isValid() const;
    std::vector<std::string> getValidationErrors() const;
};

//
// SDP Parser
//
// Parses and generates SDP files according to RFC 4566 with AES67 extensions
// Fully compatible with Riedel Artist SDP format
//
class SDPParser {
public:
    //
    // Parse SDP from file
    //
    static std::optional<SDPSession> parseFile(const std::string& filepath);

    //
    // Parse SDP from string. When it is refused, `refusal` says which line was
    // and what it should have been; the same goes to the log, once for each
    // description (see RefusalLog).
    //
    static std::optional<SDPSession> parseString(const std::string& sdp,
                                                 std::string* refusal = nullptr);

    /// What the lines of `sdp` say of the stream parseString() would open, by
    /// the same rules, whether or not it would take the description: a line
    /// that is malformed is passed over. The address is empty and the port 0
    /// when the line that should give them does not, or is not there. Any other
    /// field that no line gives has its default, so this is for showing what
    /// somebody announced and not for opening it.
    static SDPSession parseReadable(const std::string& sdp);

    //
    // Generate SDP string from session
    //
    static std::string generate(const SDPSession& session);

    /// The same for a stream this host receives: its filters are the ones it
    /// was described with. Naming sourceAddress as well, as generate() does
    /// for a stream of our own, would report a filter nobody applies.
    static std::string generateReceived(SDPSession session);

    /// Names this host as the source of a description it originates.
    ///
    /// RFC 4570 sec 3 asks a description with a multicast destination to say
    /// which source the group carries, and ST 2110-10 makes it a shall; the
    /// AMWA IS-05 suite refuses a transport file without one. The answer is
    /// the origin address, because a stream this host describes is a stream
    /// this host sends.
    ///
    /// Only for a description of our own stream. Regenerating a foreign one
    /// this way would narrow a session that took any source to one that takes
    /// a single address, and a sender transmitting from something other than
    /// the address in its o= line would then be filtered out on the wire.
    /// Does nothing when the destination is not multicast, or when the
    /// description already names a source other than 0.0.0.0.
    static void nameOwnSource(SDPSession& session);

    //
    // Write SDP session to file
    //
    static bool writeFile(const SDPSession& session, const std::string& filepath);

    //
    // Validate SDP session
    //
    static bool validate(const SDPSession& session, std::vector<std::string>* errors = nullptr);

    //
    // Create default SDP session for transmit
    //
    static SDPSession createDefaultTxSession(
        const std::string& name,
        const std::string& sourceIP,
        const std::string& multicastIP,
        uint16_t port,
        uint16_t numChannels,
        uint32_t sampleRate,
        const std::string& encoding = "L24"
    );

    //
    // Extract stream info from SDP session
    //
    static StreamInfo toStreamInfo(const SDPSession& session);

    //
    // Create SDP session from stream info
    //
    static SDPSession fromStreamInfo(const StreamInfo& info);

private:
    // One description by its parts: the session-level lines, and those of each
    // audio media. No other media is kept.
    struct Sections {
        std::vector<std::string> session;
        std::vector<std::vector<std::string>> audio;
    };
    static Sections splitSections(const std::string& sdp);

    // Which of the audio media, of which there is at least one, is the stream
    // this driver would open: the first that is valid and not a=inactive, with
    // L16 or L24 on IPv4, which is what a receiver here opens, before anything
    // else; or the first of all when none is. A port of zero is not valid
    // (RFC 3264 sec 5.1).
    //
    // Any other media goes with all its lines, wherever it stands -- the
    // address on a video's c= is the video's (RFC 4566 sec 5.7) -- and so does
    // a second description after the first.
    //
    // `base` is what the session-level lines say. The choice stops at a media
    // that is malformed, for the parser to refuse.
    static size_t chooseMedia(const SDPSession& base, const Sections& sections);

    // Reads the lines of one part into `session`. Returns what is wrong with
    // the first malformed one, empty when none is. The rest are still read,
    // since parseReadable() also serves descriptions that are refused.
    static std::string readLines(const std::vector<std::string>& lines, SDPSession& session);

    // Reads the session's lines and those of the chosen audio, with the source
    // that a filter names. `malformed` gets what is wrong with the first line
    // that is, or is left empty.
    static SDPSession readSections(const Sections& sections, std::string& malformed);

    // Parsing helper functions
    static bool parseOriginLine(const std::string& line, SDPSession& session);
    // False unless it is exactly the three fields RFC 4566 sec 5.7 gives a c=,
    // naming an address that can be one.
    static bool parseConnectionLine(const std::string& line, SDPSession& session);
    static bool parseTimingLine(const std::string& line, SDPSession& session);
    static bool parseMediaLine(const std::string& line, SDPSession& session);
    static bool parseAttributeLine(const std::string& line, SDPSession& session);

    // Attribute parsers (a=)
    static bool parseRTPMapAttribute(const std::string& value, SDPSession& session);
    static bool parsePTimeAttribute(const std::string& value, SDPSession& session);
    static bool parseFrameCountAttribute(const std::string& value, SDPSession& session);
    static bool parseSourceFilterAttribute(const std::string& value, SDPSession& session);
    static bool parsePTPRefClockAttribute(const std::string& value, SDPSession& session);
    static bool parseMediaClockAttribute(const std::string& value, SDPSession& session);

    // Generation helper functions
    static std::string generateOriginLine(const SDPSession& session);
    static std::string generateConnectionLine(const SDPSession& session);
    static std::string generateMediaLine(const SDPSession& session);
    static std::vector<std::string> generateAttributes(const SDPSession& session);

    // Utility functions
    static std::vector<std::string> splitLines(const std::string& text);
    static std::string trim(const std::string& str);
};

} // namespace AES67
