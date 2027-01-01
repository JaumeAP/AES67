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

        if !lines.address.isEmpty && !isUsableAddress(lines.address) {
            throw SDPParseError.invalidMulticastAddress(lines.address)
        }
        if let problem = lines.problem { throw problem }
        guard let format = lines.format else { throw SDPParseError.missingFormat }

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
    /// the list shows it, and the rest is what its description says. Without
    /// one nothing says its format, so it is refused.
    static func parse(_ session: UnifiedSession) throws -> ParsedSDPInfo {
        var parsed = try parse(session.sdp)
        guard let port = UInt16(exactly: session.port) else {
            throw SDPParseError.invalidPort(session.port)
        }
        parsed.name = session.name.isEmpty ? "Discovered session" : session.name
        parsed.multicastIP = session.multicastAddress
        parsed.port = port
        parsed.description = "Discovered over \(session.routeLabel) from \(session.sourceAddress)"
        parsed.ptpDomain = session.ptpDomain
        return parsed
    }

    /// An IPv4 multicast address, 224.0.0.0 to 239.255.255.255, or a unicast
    /// one, for testing.
    private static func isUsableAddress(_ address: String) -> Bool {
        guard SDPLines.isIPv4(address[...]),
            let first = address.split(separator: ".").first.flatMap({ Int($0) })
        else { return false }
        return first >= 1 && first <= 239
    }
}
