//
// SDPImport.swift
// AES67 Manager
//
// What a description that is imported from the menu or dropped on the list
// says of the stream to add.
//
// Pure values, no SwiftUI and no driver, so run-tests.sh covers it.
//

import Foundation

// MARK: - SDP Parsing Error

enum SDPParseError: LocalizedError, Equatable {
    case emptyContent
    case missingMulticastAddress
    case invalidMulticastAddress(String)
    case invalidPort(String)
    case invalidSampleRate(String)
    case invalidChannelCount(String)
    case noAudioMediaSection

    var errorDescription: String? {
        switch self {
        case .emptyContent:
            return "SDP content is empty"
        case .missingMulticastAddress:
            return "Missing multicast address (c= line)"
        case .invalidMulticastAddress(let addr):
            return "Invalid multicast address: \(addr)"
        case .invalidPort(let port):
            return "Invalid port number: \(port)"
        case .invalidSampleRate(let rate):
            return "Invalid sample rate: \(rate)"
        case .invalidChannelCount(let count):
            return "Invalid channel count: \(count)"
        case .noAudioMediaSection:
            return "No audio media section found (m=audio line)"
        }
    }
}

// MARK: - Parsed SDP Result

struct ParsedSDPInfo {
    var name: String = "Imported Stream"
    var description: String?
    var multicastIP: String = ""
    var port: UInt16 = 5004
    var numChannels: UInt16 = 2
    var sampleRate: UInt32 = 48000
    var encoding: String = "L24"
    var ttl: UInt8 = 32
    var ptpDomain: Int = 0
}

/// What an `a=rtpmap` says: "a=rtpmap:98 L24/48000/8" is L24, 48000 and 8. The
/// numbers are as they are written, which can be anything.
struct SDPAudioFormat: Equatable {
    var encoding: String
    var sampleRate: Int
    /// nil when the line gives none.
    var channels: Int?

    /// The format of the first audio in `sdp`, the first when it offers several.
    init?(sdp: String) {
        self.init(lines: SDPLines(sdp).audio)
    }

    fileprivate init?(lines: [String]) {
        let pattern = #"(L\d+|AM824)/\d+(/\d+)?"#
        for line in lines where line.hasPrefix("a=rtpmap:") {
            guard let match = line.range(of: pattern, options: .regularExpression) else { continue }
            let parts = line[match].split(separator: "/")
            encoding = String(parts[0])
            sampleRate = Int(parts[1]) ?? .max
            channels = parts.count > 2 ? Int(parts[2]) ?? .max : nil
            return
        }
        return nil
    }
}

enum SDPImport {
    /// Reads the first audio stream of `content`. What it does not state has
    /// the default of ParsedSDPInfo.
    static func parse(_ content: String, fallbackName: String? = nil) throws -> ParsedSDPInfo {
        guard !content.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            throw SDPParseError.emptyContent
        }
        let lines = SDPLines(content)
        guard let media = lines.audio.first else { throw SDPParseError.noAudioMediaSection }

        var parsed = ParsedSDPInfo()
        if let fallbackName, !fallbackName.isEmpty { parsed.name = fallbackName }

        for line in lines.session {
            let value = line.dropFirst(2).trimmingCharacters(in: .whitespaces)
            if line.hasPrefix("s="), !value.isEmpty, value != "-" {
                parsed.name = value
            } else if line.hasPrefix("i="), !value.isEmpty {
                parsed.description = value
            }
        }

        // c=IN IP4 <address>[/<ttl>], the media's own after the session's.
        for line in lines.session + lines.audio where line.hasPrefix("c=") {
            let fields = line.dropFirst(2).split(whereSeparator: { $0.isWhitespace })
            guard fields.count >= 3 else { continue }
            let address = fields[2].split(separator: "/", omittingEmptySubsequences: false)
            parsed.multicastIP = String(address[0])
            parsed.ttl = (address.count > 1 ? UInt8(address[1]) : nil) ?? ParsedSDPInfo().ttl
        }

        // m=audio <port>[/<number of ports>] RTP/AVP <payload type>
        let portField = media.split(whereSeparator: { $0.isWhitespace }).dropFirst().first ?? ""
        guard let port = UInt16(portField.prefix(while: { $0 != "/" })), port > 0 else {
            throw SDPParseError.invalidPort(String(portField))
        }
        parsed.port = port

        if let format = SDPAudioFormat(lines: lines.audio) {
            guard let sampleRate = UInt32(exactly: format.sampleRate) else {
                throw SDPParseError.invalidSampleRate(String(format.sampleRate))
            }
            parsed.encoding = format.encoding
            parsed.sampleRate = sampleRate
            if let channels = format.channels {
                guard let numChannels = UInt16(exactly: channels) else {
                    throw SDPParseError.invalidChannelCount(String(channels))
                }
                parsed.numChannels = numChannels
            }
        }

        // The channel order may give the count too: channel-order=SMPTE2110.(8)
        for line in lines.audio where line.hasPrefix("a=fmtp:") {
            guard let order = line.range(of: #"channel-order\s*=\s*SMPTE2110\.\(\d+\)"#,
                                         options: .regularExpression) else { continue }
            let count = line[order].drop(while: { $0 != "(" }).dropFirst().dropLast()
            if let channels = UInt16(count) { parsed.numChannels = channels }
        }

        parsed.ptpDomain = SDPClock.domain(in: content)

        guard !parsed.multicastIP.isEmpty else { throw SDPParseError.missingMulticastAddress }
        guard isUsableAddress(parsed.multicastIP) else {
            throw SDPParseError.invalidMulticastAddress(parsed.multicastIP)
        }
        return parsed
    }

    /// An IPv4 multicast address, 224.0.0.0 to 239.255.255.255, or a unicast
    /// one, for testing.
    private static func isUsableAddress(_ address: String) -> Bool {
        let parts = address.components(separatedBy: ".")
        guard parts.count == 4, let first = Int(parts[0]) else { return false }
        return first >= 1 && first <= 239
    }
}
