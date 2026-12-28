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
    /// The first of these lines that is not written as it has to be, among
    /// those read here: c=, m= and a=rtpmap.
    private(set) var malformed: String?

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

    /// Whether a receiver could take it now. A port of zero is not to be used
    /// (RFC 3264 sec 5.1).
    private var isUsable: Bool {
        !isInactive && !address.isEmpty && port > 0 && (format?.sampleRate ?? 0) > 0
            && format?.isCarried == true
    }

    private mutating func read(_ lines: [String]) {
        for line in lines {
            let value = line.dropFirst(2)
            var isWellFormed = true
            if line.hasPrefix("c=") {
                isWellFormed = readConnection(value)
            } else if line.hasPrefix("m=") {
                isWellFormed = readMedia(value)
            } else if line.hasPrefix("a=rtpmap:") {
                isWellFormed = readFormat(value.dropFirst("rtpmap:".count))
            } else if ["a=inactive", "a=sendonly", "a=recvonly", "a=sendrecv"].contains(line) {
                isInactive = line == "a=inactive"
            }
            if !isWellFormed && malformed == nil { malformed = line }
        }
    }

    /// IN IP4 <address>[/<ttl>[/<count>]] or IN IP6 <address>[/<count>]
    private mutating func readConnection(_ value: Substring) -> Bool {
        // Not what an earlier line said when this one cannot be read: that is
        // not where this stream is.
        address = ""
        ttl = Self.defaultTTL
        let fields = Self.fields(value)
        guard fields.count == 3, fields[0] == "IN", ["IP4", "IP6"].contains(fields[1]) else { return false }

        let parts = fields[2].split(separator: "/", omittingEmptySubsequences: false)
        isIPv4 = fields[1] == "IP4"
        if isIPv4 && parts.count > 1 {
            guard let stated = UInt8(parts[1]) else { return false }
            ttl = stated
        }
        address = String(parts[0])
        return true
    }

    /// audio <port>[/<number of ports>] <proto> <payload type> ...
    private mutating func readMedia(_ value: Substring) -> Bool {
        let fields = Self.fields(value)
        port = 0
        format = nil
        guard fields.count >= 4,
              let first = fields[1].split(separator: "/", omittingEmptySubsequences: false).first,
              let stated = UInt16(first),
              let type = UInt8(fields[3]), type < 128 else { return false }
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
        guard fields.count >= 2, let type = UInt8(fields[0]), type < 128 else { return false }
        let parts = fields[1].split(separator: "/", omittingEmptySubsequences: false)
        guard parts.count == 2 || parts.count == 3, !parts[0].isEmpty,
              let sampleRate = UInt32(parts[1]),
              let channels = parts.count == 3 ? UInt16(parts[2]) : 1, channels > 0 else { return false }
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
