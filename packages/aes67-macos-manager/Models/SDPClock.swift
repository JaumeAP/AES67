//
// SDPClock.swift
// AES67 Manager
//
// Which PTP domain a description states.
//
// Pure values, no SwiftUI and no driver, so run-tests.sh covers it.
//

import Foundation

enum SDPClock {
    /// The PTP domain of the audio stream of `lines`, or 0 when it states
    /// none, which is the domain AES67 starts from.
    ///
    /// `a=ts-refclk` is the standard place and comes first. A media's own
    /// replaces the session's whole (RFC 7273 sec 4), so one that states no
    /// domain does not leave the session's standing. `a=clock-domain:PTPv2 <n>`
    /// is RAVENNA's, and answers when no reference clock does.
    static func domain(in lines: SDPLines) -> Int {
        let ofMedia = referenceClocks(of: lines.audio)
        let referenceClock = (ofMedia.isEmpty ? referenceClocks(of: lines.session) : ofMedia)
            .filter { $0.hasPrefix("ts-refclk:ptp=") }
            .compactMap(lastNumber).last
        let clockDomain = attributes(of: lines.session + lines.audio)
            .filter { !$0.hasPrefix("ts-refclk:")
                && ($0.hasPrefix("clock-domain:") || $0.contains("ptp-domain")) }
            .compactMap(lastNumber).last
        return referenceClock ?? clockDomain ?? 0
    }

    private static func attributes(of lines: [String]) -> [Substring] {
        lines.filter { $0.hasPrefix("a=") }.map { $0.dropFirst(2) }
    }

    private static func referenceClocks(of lines: [String]) -> [Substring] {
        attributes(of: lines).filter { $0.hasPrefix("ts-refclk:") }
    }

    /// The last field of an attribute as a domain, which is one octet
    /// (IEEE 1588). The last and not the first number: the 2 of
    /// `clock-domain:PTPv2 5` is the version of the protocol.
    private static func lastNumber(of attribute: Substring) -> Int? {
        let fields = attribute.split(whereSeparator: { $0 == ":" || $0 == "=" || $0.isWhitespace })
        return fields.last.flatMap { UInt8($0) }.map(Int.init)
    }
}
