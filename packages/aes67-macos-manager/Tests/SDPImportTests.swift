//
// SDPImportTests.swift
// AES67 Manager
//
// What is read of a description that is imported, dropped or listed.
//

import Foundation

private func refusal(_ sdp: String) -> SDPParseError? {
    do {
        _ = try SDPImport.parse(sdp)
        return nil
    } catch {
        return error as? SDPParseError
    }
}

func runSDPImportTests() {
    let lines = ["v=0", "s=Stage", "i=Left and right", "c=IN IP4 239.69.0.1/15", "t=0 0",
                 "m=audio 5006 RTP/AVP 97", "a=rtpmap:97 L16/96000/6",
                 "a=ts-refclk:ptp=IEEE1588-2008:00-1D-C1-FF-FE-12-34-56:5"]

    // CRLF is what SDP writes and is one Character in Swift; LF is what a file
    // that somebody edited has.
    for (ending, called) in [("\r\n", "CRLF"), ("\n", "LF")] {
        let sdp = lines.joined(separator: ending) + ending
        let format = SDPAudioFormat(sdp: sdp)
        check(format?.encoding == "L16", "encoding, \(called)")
        check(format?.sampleRate == 96000, "sample rate, \(called)")
        check(format?.channels == 6, "channels, \(called)")

        let parsed = try? SDPImport.parse(sdp, fallbackName: "file")
        checkEqual(parsed?.name, "Stage", "name, \(called)")
        checkEqual(parsed?.description, "Left and right", "description, \(called)")
        checkEqual(parsed?.multicastIP, "239.69.0.1", "address, \(called)")
        checkEqual(parsed?.encoding, "L16", "imported encoding, \(called)")
        check(parsed?.ttl == 15, "TTL, \(called)")
        check(parsed?.port == 5006, "port, \(called)")
        check(parsed?.sampleRate == 96000, "imported sample rate, \(called)")
        check(parsed?.numChannels == 6, "imported channels, \(called)")
        check(parsed?.ptpDomain == 5, "domain, \(called)")

        let destination = SessionList.destination(in: sdp)
        checkEqual(destination.address, "239.69.0.1", "destination, \(called)")
        check(destination.port == 5006, "destination port, \(called)")
    }

    // The first audio, whole, by every reader: the clock already took it.
    let head = "v=0\r\ns=-\r\nc=IN IP4 239.1.1.1/32\r\n"
    let video = "m=video 5000 RTP/AVP 96\r\nc=IN IP4 239.1.1.9/7\r\na=rtpmap:96 raw/90000\r\n"
    let first = "m=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n"
    let second = "m=audio 5010 RTP/AVP 98\r\nc=IN IP4 239.1.1.2/32\r\na=rtpmap:98 L16/44100/2\r\n"
    let several = head + video + first + second
    let taken = try? SDPImport.parse(several, fallbackName: "file")
    check(taken?.port == 5004 && taken?.multicastIP == "239.1.1.1" && taken?.ttl == 32,
          "imported from the first audio")
    check(taken?.sampleRate == 48000 && taken?.numChannels == 8 && taken?.encoding == "L24",
          "imported format of the first audio")
    checkEqual(taken?.name, "file", "a dash is no name")
    let listed = SessionList.destination(in: several)
    check(listed.port == 5004 && listed.address == "239.1.1.1", "destination of the first audio")
    check(SDPAudioFormat(sdp: several)?.channels == 8, "format of the first audio")
    // What the media states goes before what the session does.
    let own = try? SDPImport.parse(head + second)
    check(own?.multicastIP == "239.1.1.2" && own?.port == 5010, "the media's own address")
    let ordered = "a=fmtp:97 channel-order=SMPTE2110.(6)\r\n"
    check((try? SDPImport.parse(head + first + ordered))?.numChannels == 6, "channels of the order")

    // What is refused, and why.
    let media = "m=audio 5004 RTP/AVP 97\r\n"
    check(refusal(" \r\n") == .emptyContent, "nothing in it")
    check(refusal(head + video) == .noAudioMediaSection, "no audio")
    check(refusal("v=0\r\n" + media) == .missingMulticastAddress, "no address")
    check(refusal("c=IN IP4 host.example\r\n" + media) == .invalidMulticastAddress("host.example"),
          "not an address")
    check(refusal(head + "m=audio 70000 RTP/AVP 97\r\n") == .invalidPort("70000"), "no such port")
    check(refusal(head + media + "a=rtpmap:97 L24/48000/70000\r\n") == .invalidChannelCount("70000"),
          "more channels than can be counted")
    check(refusal(head + media + "a=rtpmap:97 L24/4294967296/2\r\n") == .invalidSampleRate("4294967296"),
          "more hertz than can be counted")
    check((try? SDPImport.parse(head + media + "a=rtpmap:97 L24/48000/0\r\n"))?.numChannels == 0,
          "no channels are left to addStream to refuse")
}
