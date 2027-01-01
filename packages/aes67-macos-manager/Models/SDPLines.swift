//
// SDPLines.swift
// AES67 Manager
//
// The lines of a description that are about the stream it is read for, and
// where that stream is. Every reader of SDP in the app starts here, so that
// all of them take the same audio and end a line in the same place.
//
// Which audio that is, is the driver's rule and not one of our own: see
// SDPParser::chooseMedia (packages/aes67-core/Driver/SDPParser.cpp). The first
// that is valid and not a=inactive, with L16 or L24 on IPv4, before anything
// else; then the first in AM824 or on IPv6; or the first of all when none is
// valid. One that is malformed ends the search and is taken, for the import to
// refuse. A change there needs one here.
//
// Pure values, no SwiftUI and no driver, so run-tests.sh covers it.
//

import Foundation

/// What an `a=rtpmap` says: "a=rtpmap:98 L24/48000/8" is L24, 48000 and 8.
struct SDPAudioFormat: Equatable {
    var encoding: String
    var sampleRate: UInt32
    var channels: UInt16

    /// The encodings the driver can describe.
    var isCarried: Bool { ["L16", "L24", "AM824"].contains(encoding) }
}

// MARK: - SDP Parsing Error

enum SDPParseError: LocalizedError, Equatable {
    case emptyContent
    case noAudioMediaSection
    case malformedLine(String)
    case missingSessionName
    case missingFormat
    case unsupportedEncoding(String)
    case invalidSampleRate
    case invalidPort(Int)
    case missingMulticastAddress
    case invalidMulticastAddress(String)

    var errorDescription: String? {
        switch self {
        case .emptyContent:
            return "SDP content is empty"
        case .noAudioMediaSection:
            return "No audio media section found (m=audio line)"
        case .malformedLine(let line):
            return "A line of the SDP cannot be read: \(line.prefix(120))"
        case .missingSessionName:
            return "Missing session name (s= line)"
        case .missingFormat:
            return "Nothing says the format of the audio (a=rtpmap line)"
        case .invalidSampleRate:
            return "Invalid sample rate: 0"
        case .unsupportedEncoding(let encoding):
            return "Unsupported encoding: \(encoding.prefix(120))"
        case .invalidPort(let port):
            return "Invalid port number: \(port)"
        case .missingMulticastAddress:
            return "Missing multicast address (c= line)"
        case .invalidMulticastAddress(let addr):
            return "Invalid multicast address: \(addr.prefix(120))"
        }
    }
}

struct SDPLines {
    /// The lines before any media, which hold for all of them.
    private(set) var session: [String] = []
    /// The chosen audio media, from its m= line; empty when there is none. The
    /// lines of any other media are left out, since a video's c= is the
    /// video's (RFC 4566 sec 5.7).
    private(set) var audio: [String] = []

    /// The c= of the media, or else of the session: its address without the
    /// TTL, empty when there is none that can be read, and the TTL.
    private(set) var address = ""
    private(set) var ttl = Self.defaultTTL
    /// The port of the m= line, or 0.
    private(set) var port: UInt16 = 0
    /// The format of the payload type that the m= line names first, or nil
    /// when nothing says what it is.
    private(set) var format: SDPAudioFormat?
    /// The first of these lines that is not written as it has to be, by the
    /// rules of the driver (SDPParser::readLines).
    private(set) var malformed: String?

    private var hasSessionName = false
    private var isIPv4 = true
    private var isInactive = false
    private var payloadType: UInt8?

    static let defaultTTL: UInt8 = 32

    init(_ sdp: String) {
        var medias: [[String]] = []
        var inMedia = false
        var inAudio = false
        // Character.isNewline rather than a comparison against "\n" and
        // "\r": Swift reads CRLF as ONE Character, so a line ending written
        // the way SDP writes it matches neither of them and the whole
        // description arrives as a single line.
        for rawLine in sdp.split(whereSeparator: { $0.isNewline }) {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            // Both belong before any media (RFC 4566 sec 5), so one after a
            // media opens another description.
            if inMedia && (line.hasPrefix("v=") || line.hasPrefix("o=")) { break }
            if line.hasPrefix("m=") {
                inMedia = true
                inAudio = Self.fields(line.dropFirst(2)).first == "audio"
                if inAudio { medias.append([]) }
            }
            // A name may be one space (RFC 4566 sec 5.3), which the trimmed
            // line has lost.
            if !inMedia && line.hasPrefix("s=") {
                let name = rawLine.drop(while: { $0.isWhitespace }).dropFirst(2)
                hasSessionName = line.count > 2 || (!name.isEmpty && name.allSatisfy { $0 == " " })
            }
            if inAudio {
                medias[medias.count - 1].append(line)
            } else if !inMedia {
                session.append(line)
            }
        }

        read(session)
        let ofSession = self
        var fallback: SDPLines?
        for (index, media) in medias.enumerated() {
            var candidate = ofSession
            candidate.audio = media
            candidate.malformed = nil
            candidate.read(media)
            let isMalformed = candidate.malformed != nil
            candidate.malformed = ofSession.malformed ?? candidate.malformed
            if index == 0 { self = candidate }

            if isMalformed {
                self = candidate
                return
            }
            guard candidate.isUsable else { continue }
            if candidate.isIPv4 && candidate.format?.encoding != "AM824" {
                self = candidate
                return
            }
            fallback = fallback ?? candidate
        }
        if let fallback { self = fallback }
    }

    /// What keeps this from being a stream, or nil. A port of zero is not to
    /// be used (RFC 3264 sec 5.1).
    var problem: SDPParseError? {
        if address.isEmpty { return .missingMulticastAddress }
        if port == 0 { return .invalidPort(0) }
        guard let format else { return .missingFormat }
        if !format.isCarried { return .unsupportedEncoding(format.encoding) }
        if format.sampleRate == 0 { return .invalidSampleRate }
        return hasSessionName ? nil : .missingSessionName
    }

    /// Whether a receiver could take it now.
    private var isUsable: Bool { !isInactive && problem == nil }

    /// Four numbers up to 255, none with a leading zero, as isIPv4Literal of
    /// the driver's SDPFields.cpp takes them.
    static func isIPv4(_ text: Substring) -> Bool {
        let octets = text.split(separator: ".", omittingEmptySubsequences: false)
        return octets.count == 4
            && octets.allSatisfy { number($0, upTo: 255) != nil && ($0.count == 1 || $0.first != "0") }
    }

    /// The same for isIPv6Literal.
    private static func isIPv6(_ text: Substring) -> Bool {
        // Sixteen-bit groups on one side of a "::", or nil for what is not.
        func groups(_ side: Substring, last: Bool) -> Int? {
            if side.isEmpty { return 0 }
            let parts = side.split(separator: ":", omittingEmptySubsequences: false)
            var count = 0
            for (index, part) in parts.enumerated() {
                if last && index == parts.count - 1 && isIPv4(part) {
                    count += 2
                } else if (1...4).contains(part.count) && part.allSatisfy({ $0.isASCII && $0.isHexDigit }) {
                    count += 1
                } else {
                    return nil
                }
            }
            return count
        }
        guard let gap = text.range(of: "::") else { return groups(text, last: true) == 8 }
        guard let before = groups(text[..<gap.lowerBound], last: false),
            let after = groups(text[gap.upperBound...], last: true)
        else { return false }
        return before + after <= 7
    }

    /// The same for isHostName.
    private static func isHostName(_ text: Substring) -> Bool {
        guard (4...255).contains(text.utf8.count) else { return false }
        var labels = text.split(separator: ".", omittingEmptySubsequences: false)
        if labels.last?.isEmpty == true { labels.removeLast() }  // a rooted name
        guard let last = labels.last, !last.allSatisfy({ isDigit($0) }) else { return false }
        return labels.allSatisfy { label in
            (1...63).contains(label.count) && label.first != "-" && label.last != "-"
                && label.allSatisfy { $0.isASCII && ($0.isLetter || $0.isNumber || $0 == "-" || $0 == "_") }
        }
    }

    private static func isAddress(_ address: Substring, ofType type: Substring) -> Bool {
        switch type {
        case "IP4": return isIPv4(address) || isHostName(address)
        case "IP6": return isIPv6(address) || isHostName(address)
        default: return false
        }
    }

    private static func isDigit(_ character: Character) -> Bool { "0"..."9" ~= character }

    /// Digits only: Swift's own conversion takes a sign too.
    private static func number(_ text: Substring, upTo max: UInt64) -> UInt64? {
        guard !text.isEmpty, text.allSatisfy({ isDigit($0) }), let value = UInt64(text),
            value <= max
        else { return nil }
        return value
    }

    private mutating func read(_ lines: [String]) {
        for line in lines {
            let value = line.dropFirst(2)
            var isWellFormed = true
            if line.hasPrefix("c=") {
                isWellFormed = readConnection(value)
            } else if line.hasPrefix("m=") {
                isWellFormed = readMedia(value)
            } else if line.hasPrefix("v=") {
                isWellFormed = value.trimmingCharacters(in: .whitespaces) == "0"
            } else if line.hasPrefix("o=") {
                isWellFormed = Self.isOrigin(value)
            } else if line.hasPrefix("t=") {
                let times = Self.fields(value)
                isWellFormed =
                    times.count >= 2
                    && times.prefix(2).allSatisfy { Self.number($0, upTo: .max) != nil }
            } else if line.hasPrefix("a=") {
                isWellFormed = readAttribute(value)
            }
            if !isWellFormed && malformed == nil { malformed = line }
        }
    }

    /// <username> <sess-id> <sess-version> IN IP4|IP6 <address>
    private static func isOrigin(_ value: Substring) -> Bool {
        let fields = Self.fields(value)
        return fields.count == 6 && fields[3] == "IN" && isAddress(fields[5], ofType: fields[4])
            && number(fields[1], upTo: .max) != nil && number(fields[2], upTo: .max) != nil
    }

    /// The attributes that the driver can refuse, and the direction.
    private mutating func readAttribute(_ attribute: Substring) -> Bool {
        let parts = attribute.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false)
        let value = parts.count > 1 ? parts[1] : ""
        switch parts.first ?? "" {
        case "rtpmap":
            return readFormat(value)
        case "ptime":
            // Milliseconds, with decimals, read as std::stod does: what
            // follows the number is let be.
            let text = String(value)
            return text.withCString { start in
                var end: UnsafeMutablePointer<CChar>?
                let time = strtod(start, &end)
                return end.map { UnsafePointer($0) != start } == true && time > 0 && time <= 1000
            }
        case "framecount":
            // The first number of a range such as "64-192".
            var text = value.drop(while: { $0.isWhitespace })
            if text.first == "+" { text = text.dropFirst() }
            return Self.number(text.prefix(while: { Self.isDigit($0) }), upTo: UInt64(UInt32.max)) != nil
        case "source-filter":
            let tokens = Self.fields(value)
            return tokens.count >= 5 && ["incl", "excl"].contains(tokens[0].lowercased())
        case "inactive", "sendonly", "recvonly", "sendrecv":
            isInactive = parts[0] == "inactive"
            return true
        default:
            return true
        }
    }

    /// IN IP4 <address>[/<ttl>[/<count>]] or IN IP6 <address>[/<count>]
    private mutating func readConnection(_ value: Substring) -> Bool {
        // Not what an earlier line said when this one cannot be read: that is
        // not where this stream is.
        address = ""
        ttl = Self.defaultTTL
        let fields = Self.fields(value)
        guard fields.count == 3, fields[0] == "IN" else { return false }

        let parts = fields[2].split(separator: "/", omittingEmptySubsequences: false)
        guard Self.isAddress(parts[0], ofType: fields[1]) else { return false }
        isIPv4 = fields[1] == "IP4"
        var stated = Self.defaultTTL
        var countAt = 1
        if isIPv4 && parts.count > 1 {
            guard let number = Self.number(parts[1], upTo: 255) else { return false }
            stated = UInt8(number)
            countAt = 2
        }
        guard parts.count <= countAt + 1,
            parts.count <= countAt || Self.number(parts[countAt], upTo: UInt64(UInt32.max)) != nil
        else { return false }
        ttl = stated
        address = String(parts[0])
        return true
    }

    /// audio <port>[/<number of ports>] <proto> <payload type> ...
    private mutating func readMedia(_ value: Substring) -> Bool {
        let fields = Self.fields(value)
        port = 0
        format = nil
        guard fields.count >= 4 else { return false }
        let ports = fields[1].split(separator: "/", omittingEmptySubsequences: false)
        guard ports.count <= 2, ports.allSatisfy({ Self.number($0, upTo: 65535) != nil }),
            let stated = UInt16(ports[0]),
            let type = Self.number(fields[3], upTo: 127).map(UInt8.init)
        else { return false }
        port = stated
        payloadType = type
        // The two that need no a=rtpmap (RFC 3551 table 4).
        if type == 10 || type == 11 {
            format = SDPAudioFormat(encoding: "L16", sampleRate: 44100, channels: type == 10 ? 2 : 1)
        }
        return true
    }

    /// <payload type> <encoding>/<clock rate>[/<channels>], where one channel
    /// needs no number (RFC 4566 sec 6).
    private mutating func readFormat(_ value: Substring) -> Bool {
        let fields = Self.fields(value)
        guard fields.count >= 2,
            let type = Self.number(fields[0], upTo: 127).map(UInt8.init)
        else { return false }
        let parts = fields[1].split(separator: "/", omittingEmptySubsequences: false)
        guard parts.count == 2 || parts.count == 3, !parts[0].isEmpty,
            let sampleRate = Self.number(parts[1], upTo: UInt64(UInt32.max)).map(UInt32.init),
            let channels = parts.count == 3 ? Self.number(parts[2], upTo: 65535).map(UInt16.init) : 1,
            channels > 0
        else { return false }
        // One for another payload type is well formed and not ours.
        if type == payloadType {
            // The names are case-insensitive (RFC 4855 sec 3).
            format = SDPAudioFormat(encoding: parts[0].uppercased(), sampleRate: sampleRate, channels: channels)
        }
        return true
    }

    private static func fields(_ value: Substring) -> [Substring] {
        value.split(whereSeparator: { $0.isWhitespace })
    }
}
