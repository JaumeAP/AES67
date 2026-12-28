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
    case unsupportedEncoding(String)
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
    /// Reads the audio stream of `content`. What it does not state has the
    /// default of ParsedSDPInfo.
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

        if let format = lines.format {
            guard format.isCarried else { throw SDPParseError.unsupportedEncoding(format.encoding) }
            parsed.encoding = format.encoding
            parsed.sampleRate = format.sampleRate
            parsed.numChannels = format.channels
        }

        // The channel order may give the count too: channel-order=SMPTE2110.(8)
        for line in lines.audio where line.hasPrefix("a=fmtp:") {
            guard let order = line.range(of: #"channel-order\s*=\s*SMPTE2110\.\(\d+\)"#,
                                         options: .regularExpression) else { continue }
            let count = line[order].drop(while: { $0 != "(" }).dropFirst().dropLast()
            if let channels = UInt16(count) { parsed.numChannels = channels }
        }

        parsed.ptpDomain = SDPClock.domain(in: content)
        parsed.ttl = lines.ttl
        parsed.port = lines.port
        parsed.multicastIP = lines.address

        guard parsed.port > 0 else { throw SDPParseError.invalidPort(0) }
        guard !parsed.multicastIP.isEmpty else { throw SDPParseError.missingMulticastAddress }
        guard isUsableAddress(parsed.multicastIP) else {
            throw SDPParseError.invalidMulticastAddress(parsed.multicastIP)
        }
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
