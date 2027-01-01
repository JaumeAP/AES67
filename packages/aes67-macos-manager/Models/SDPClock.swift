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
        // The last line says it, whether or not it can be read, as in the
        // driver (SDPParser.cpp). Both sides read the same cases:
        // aes67-core/Tests/fixtures/sdp-clock-domain.txt.
        let clockDomain = attributes(of: lines.session + lines.audio)
            .map { $0.split(separator: ":", maxSplits: 1, omittingEmptySubsequences: false) }
            .last { $0.first == "clock-domain" }
            .flatMap(ravennaDomain)
        return referenceClock ?? clockDomain ?? 0
    }

    /// The domain of the parts of `clock-domain:PTPv2 <n>`, and of no other
    /// protocol or form.
    private static func ravennaDomain(of parts: [Substring]) -> Int? {
        guard parts.count == 2 else { return nil }
        let fields = parts[1].split(whereSeparator: \.isWhitespace)
        guard fields.count == 2, fields[0] == "PTPv2",
            fields[1].allSatisfy({ "0"..."9" ~= $0 })
        else { return nil }
        return UInt8(fields[1]).map(Int.init)
    }

    private static func attributes(of lines: [String]) -> [Substring] {
        lines.filter { $0.hasPrefix("a=") }.map { $0.dropFirst(2) }
    }

    private static func referenceClocks(of lines: [String]) -> [Substring] {
        attributes(of: lines).filter { $0.hasPrefix("ts-refclk:") }
    }

    /// The last field of a reference clock as a domain, which is one octet
    /// (IEEE 1588). The last and not the first number: a gmid comes before it.
    private static func lastNumber(of attribute: Substring) -> Int? {
        let fields = attribute.split(whereSeparator: { $0 == ":" || $0 == "=" || $0.isWhitespace })
        return fields.last.flatMap { UInt8($0) }.map(Int.init)
    }
}
