//
// SDPLines.swift
// AES67 Manager
//
// The lines of a description that are about the stream it is read for. Every
// reader of SDP in the app starts here, so that all of them take the same audio
// and end a line in the same place.
//
// Pure values, no SwiftUI and no driver, so run-tests.sh covers it.
//

import Foundation

struct SDPLines {
    /// The lines before any media, which hold for all of them.
    var session: [String] = []
    /// The first audio media, from its m= line; empty when there is none. The
    /// lines of any other media are left out, since a video's c= is the
    /// video's (RFC 4566 sec 5.7).
    var audio: [String] = []

    init(_ sdp: String) {
        var inSession = true
        // Character.isNewline rather than a comparison against "\n" and
        // "\r": Swift reads CRLF as ONE Character, so a line ending written
        // the way SDP writes it matches neither of them and the whole
        // description arrives as a single line.
        for rawLine in sdp.split(whereSeparator: { $0.isNewline }) {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            if line.hasPrefix("m=") {
                if !audio.isEmpty { return }
                inSession = false
                if line.hasPrefix("m=audio ") { audio.append(line) }
            } else if inSession {
                session.append(line)
            } else if !audio.isEmpty {
                audio.append(line)
            }
        }
    }
}
