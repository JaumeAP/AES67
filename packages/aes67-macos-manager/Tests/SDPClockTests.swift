//
// SDPClockTests.swift
// AES67 Manager
//
// The PTP domain that an imported description states.
//

import Foundation

private func domain(_ sdp: String) -> Int {
    SDPClock.domain(in: SDPLines(sdp))
}

func runSDPClockTests() {
    let head = "v=0\r\ns=Stage\r\nc=IN IP4 239.69.0.1/32\r\n"
    let audio = "m=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n"
    let clock = "a=ts-refclk:ptp=IEEE1588-2008:00-1D-C1-FF-FE-12-34-56"

    // The 2 of PTPv2 is the version of the protocol, not a domain.
    check(
        domain(head + audio + "a=clock-domain:PTPv2 5\r\n") == 5,
        "clock-domain names its domain last")
    check(
        domain(head + "a=clock-domain:PTPv2 5\r\n" + audio) == 5,
        "clock-domain of the session")
    check(
        domain(head + audio + "a=clock-domain:PTPv2\r\n") == 0,
        "clock-domain without a domain")

    // The cases the driver reads too.
    // swiftc is given relative paths, and so is #filePath: made absolute before
    // climbing, because a relative URL may lose its leading "..".
    let packages = URL(fileURLWithPath: #filePath).absoluteURL
        .deletingLastPathComponent().deletingLastPathComponent().deletingLastPathComponent()
    let shared =
        packages
        .appendingPathComponent("aes67-core/Tests/fixtures/sdp-clock-domain.txt")
    let cases = ((try? String(contentsOf: shared, encoding: .utf8)) ?? "")
        .split(separator: "\n").filter { !$0.hasPrefix("#") }
    check(!cases.isEmpty, "the shared clock domain cases are read")
    for line in cases {
        let fields = line.split(separator: "|").map(String.init)
        let sdp = head + audio + fields.dropFirst().map { $0 + "\r\n" }.joined()
        check(domain(sdp) == Int(fields[0]), "shared case \(line)")
    }

    // The two forms of RFC 7273.
    check(domain(head + audio + clock + ":5\r\n") == 5, "ts-refclk, bare domain")
    check(
        domain(head + audio + clock + ":domain-nmbr=5\r\n") == 5,
        "ts-refclk, domain-nmbr")
    check(
        domain(head + audio + clock + ":5\r\na=clock-domain:PTPv2 6\r\n") == 5,
        "ts-refclk before clock-domain")
    check(
        domain(head + audio + clock + "\r\na=clock-domain:PTPv2 6\r\n") == 6,
        "clock-domain when ts-refclk states none")

    // The media's clock replaces the session's (RFC 7273 sec 4).
    check(domain(head + clock + ":9\r\n" + audio) == 9, "the session's clock")
    check(
        domain(head + clock + ":9\r\n" + audio + clock + ":5\r\n") == 5,
        "the media's clock before the session's")
    check(
        domain(head + clock + ":9\r\n" + audio + clock + "\r\n") == 0,
        "a media's clock without a domain replaces the session's")

    // Only the first audio's, only attributes, only PTP, only one octet.
    check(
        domain(head + "m=video 5006 RTP/AVP 96\r\n" + clock + ":4\r\n" + audio) == 0,
        "a video's clock is the video's")
    check(
        domain(head + audio + audio + clock + ":4\r\n") == 0,
        "a second audio's clock is its own")
    check(
        domain(head + "i=ts-refclk:ptp=IEEE1588-2008:x:44\r\n" + audio) == 0,
        "a title is not an attribute")
    check(
        domain(head + audio + "a=ts-refclk:ntp=192.0.2.1:123\r\n") == 0,
        "an NTP port is not a domain")
    check(domain(head + audio + clock + ":256\r\n") == 0, "no domain above 255")
    check(domain(head + audio) == 0, "none stated")
}
