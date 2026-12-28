//
// SDPImport.swift
// AES67 Manager
//
// What a description says of the stream to add, whether it is imported from
// the menu, dropped on the list or that of a session found on the network.
//
// Pure values, no SwiftUI and no driver, so run-tests.sh covers it.
//

import Foundation

// MARK: - SDP Parsing Error

enum SDPParseError: LocalizedError, Equatable {
    case emptyContent
    case noAudioMediaSection
    case malformedLine(String)
    case missingFormat
    case unsupportedEncoding(String)
    case invalidSampleRate(UInt32)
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
        case .missingFormat:
            return "Nothing says the format of the audio (a=rtpmap line)"
        case .invalidSampleRate(let rate):
            return "Invalid sample rate: \(rate)"
        case .unsupportedEncoding(let encoding):
            return "Unsupported encoding: \(encoding.prefix(120))"
        case .invalidPort(let port):
            return "Invalid port number: \(port)"
        case .missingMulticastAddress:
            return "Missing multicast address (c= line)"
        case .invalidMulticastAddress(let addr):
            return "Invalid multicast address: \(addr)"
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
    var ttl: UInt8 = SDPLines.defaultTTL
    var ptpDomain: Int = 0
}

enum SDPImport {
    /// Reads the audio stream of `content`. Where it is and its format have to
    /// be stated, as the driver asks; the name, the TTL and the PTP domain
    /// have the default of ParsedSDPInfo when they are not.
    static func parse(_ content: String, fallbackName: String? = nil) throws -> ParsedSDPInfo {
        guard !content.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty else {
            throw SDPParseError.emptyContent
        }
        let lines = SDPLines(content)
        guard !lines.audio.isEmpty else { throw SDPParseError.noAudioMediaSection }
        if let line = lines.malformed { throw SDPParseError.malformedLine(line) }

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

        guard !lines.address.isEmpty else { throw SDPParseError.missingMulticastAddress }
        guard isUsableAddress(lines.address) else {
            throw SDPParseError.invalidMulticastAddress(lines.address)
        }
        guard lines.port > 0 else { throw SDPParseError.invalidPort(0) }
        guard let format = lines.format else { throw SDPParseError.missingFormat }
        guard format.isCarried else { throw SDPParseError.unsupportedEncoding(format.encoding) }
        guard format.sampleRate > 0 else { throw SDPParseError.invalidSampleRate(0) }

        parsed.multicastIP = lines.address
        parsed.ttl = lines.ttl
        parsed.port = lines.port
        parsed.encoding = format.encoding
        parsed.sampleRate = format.sampleRate
        parsed.numChannels = format.channels
        parsed.ptpDomain = SDPClock.domain(in: lines)
        return parsed
    }

    /// The stream of a session that was found on the network. It is added as
    /// the list shows it, and the rest is what its description says, or the
    /// defaults when nobody handed one over.
    static func parse(_ session: UnifiedSession) throws -> ParsedSDPInfo {
        var parsed = session.sdp.isEmpty ? ParsedSDPInfo() : try parse(session.sdp)
        guard let port = UInt16(exactly: session.port) else {
            throw SDPParseError.invalidPort(session.port)
        }
        parsed.name = session.name.isEmpty ? "Discovered session" : session.name
        parsed.multicastIP = session.multicastAddress
        parsed.port = port
        parsed.description = "Discovered over \(session.routeLabel) from \(session.sourceAddress)"
        // One known only by NMOS is listed with domain 0 whatever it states.
        if session.routes != [.nmos] { parsed.ptpDomain = session.ptpDomain }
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
