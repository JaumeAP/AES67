//
// SDPClock.swift
// AES67 Manager
//
// Which PTP domain a description that is imported or dropped states.
//
// Pure values, no SwiftUI and no driver, so run-tests.sh covers it.
//

import Foundation

enum SDPClock {
    /// The PTP domain of the first audio stream in `sdp`, or 0 when it states
    /// none, which is the domain AES67 starts from.
    ///
    /// `a=ts-refclk` is the standard place and comes first. A media's own
    /// replaces the session's whole (RFC 7273 sec 4), so one that states no
    /// domain does not leave the session's standing. `a=clock-domain:PTPv2 <n>`
    /// is RAVENNA's, and answers when no reference clock does.
    static func domain(in sdp: String) -> Int {
        var referenceClock: Int?
        var clockDomain: Int?
        var inSession = true
        var inAudio = false
        var mediaNamedClock = false

        // Character.isNewline: Swift reads CRLF as one Character, see
        // SessionList.destination(in:).
        for rawLine in sdp.split(whereSeparator: { $0.isNewline }) {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            if line.hasPrefix("m=") {
                if inAudio { break }
                inSession = false
                inAudio = line.hasPrefix("m=audio ")
                continue
            }
            guard inSession || inAudio, line.hasPrefix("a=") else { continue }

            let attribute = line.dropFirst(2)
            if attribute.hasPrefix("ts-refclk:") {
                if inAudio && !mediaNamedClock {
                    referenceClock = nil
                    mediaNamedClock = true
                }
                if attribute.hasPrefix("ts-refclk:ptp="), let stated = lastNumber(of: attribute) {
                    referenceClock = stated
                }
            } else if attribute.hasPrefix("clock-domain:") || attribute.contains("ptp-domain") {
                clockDomain = lastNumber(of: attribute) ?? clockDomain
            }
        }
        return referenceClock ?? clockDomain ?? 0
    }

    /// The last field of an attribute as a domain, which is one octet
    /// (IEEE 1588). The last and not the first number: the 2 of
    /// `clock-domain:PTPv2 5` is the version of the protocol.
    private static func lastNumber(of attribute: Substring) -> Int? {
        let fields = attribute.split(whereSeparator: { $0 == ":" || $0 == "=" || $0.isWhitespace })
        return fields.last.flatMap { UInt8($0) }.map(Int.init)
    }
}
