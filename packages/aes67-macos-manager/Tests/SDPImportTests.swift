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
    let lines = [
        "v=0", "s=Stage", "i=Left and right", "c=IN IP4 239.69.0.1/15", "t=0 0",
        "m=audio 5006 RTP/AVP 97", "a=rtpmap:97 L16/96000/6",
        "a=ts-refclk:ptp=IEEE1588-2008:00-1D-C1-FF-FE-12-34-56:5",
    ]

    // CRLF is what SDP writes and is one Character in Swift; LF is what a file
    // that somebody edited has.
    for (ending, called) in [("\r\n", "CRLF"), ("\n", "LF")] {
        let sdp = lines.joined(separator: ending) + ending
        let format = SDPLines(sdp).format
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

    // One audio, whole, by every reader.
    let head = "v=0\r\ns=-\r\nc=IN IP4 239.1.1.1/32\r\n"
    let video = "m=video 5000 RTP/AVP 96\r\nc=IN IP4 239.1.1.9/7\r\na=rtpmap:96 raw/90000\r\n"
    let first = "m=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n"
    let second = "m=audio 5010 RTP/AVP 98\r\nc=IN IP4 239.1.1.2/32\r\na=rtpmap:98 L16/44100/2\r\n"
    let several = head + video + first + second
    let taken = try? SDPImport.parse(several, fallbackName: "file")
    check(
        taken?.port == 5004 && taken?.multicastIP == "239.1.1.1" && taken?.ttl == 32,
        "imported from the first audio")
    check(
        taken?.sampleRate == 48000 && taken?.numChannels == 8 && taken?.encoding == "L24",
        "imported format of the first audio")
    checkEqual(taken?.name, "file", "a dash is no name")
    let listed = SessionList.destination(in: several)
    check(listed.port == 5004 && listed.address == "239.1.1.1", "destination of the first audio")
    // What the media states goes before what the session does.
    let own = try? SDPImport.parse(head + second)
    check(own?.multicastIP == "239.1.1.2" && own?.port == 5010, "the media's own address")
    // SMPTE ST 2110-30 sec 6.2.2: 51 is the layout 5.1, and not a count.
    let surround =
        "m=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/6\r\n"
        + "a=fmtp:97 channel-order=SMPTE2110.(51)\r\n"
    check((try? SDPImport.parse(head + surround))?.numChannels == 6, "a layout is not a count")

    // What is refused, and why.
    let media = "m=audio 5004 RTP/AVP 97\r\n"
    check(refusal(" \r\n") == .emptyContent, "nothing in it")
    check(refusal(head + video) == .noAudioMediaSection, "no audio")
    check(refusal("v=0\r\n" + media) == .missingMulticastAddress, "no address")
    check(
        refusal("c=IN IP4 host.example\r\n" + media) == .invalidMulticastAddress("host.example"),
        "not an address")
    check(refusal(head + "m=audio 70000 RTP/AVP 97\r\n") == .malformedLine("m=audio 70000 RTP/AVP 97"), "no such port")
    check(
        refusal(head + media + "a=rtpmap:97 L24/48000/70000\r\n") == .malformedLine("a=rtpmap:97 L24/48000/70000"),
        "more channels than can be counted")
    check(
        refusal(head + media + "a=rtpmap:97 L24/4294967296/2\r\n") == .malformedLine("a=rtpmap:97 L24/4294967296/2"),
        "more hertz than can be counted")
    check(
        refusal(head + media + "a=rtpmap:97 L24/48000/0\r\n") == .malformedLine("a=rtpmap:97 L24/48000/0"),
        "no channels")
    check(
        refusal(head + media + "a=rtpmap:97 opus/48000/2\r\n") == .unsupportedEncoding("OPUS"),
        "an encoding that is not carried")
    check(refusal(head + media) == .missingFormat, "a format that nothing says")
    check(refusal(head + media + "a=rtpmap:97 L24/0/2\r\n") == .invalidSampleRate, "a rate of nothing")
    check(refusal("v=0\r\nc=IN IP4 239.1.1.1/32\r\n" + first) == .missingSessionName, "no name")
    check(
        refusal("s=x\r\nc=IN IP4 239.1.1.999\r\n" + first) == .malformedLine("c=IN IP4 239.1.1.999"),
        "an octet above 255")
    let long = String(repeating: "a", count: 200) + ".example"
    let said = SDPParseError.invalidMulticastAddress(long).errorDescription ?? ""
    check(said.hasSuffix(String(repeating: "a", count: 120)) && said.count < 160, "a long address is cut")
    check(refusal(head + "m=audio 0 RTP/AVP 97\r\n") == .invalidPort(0), "a media that is not to be used")

    // A session of the list: as it is shown, and the rest by its description.
    func session(_ routes: [SessionDiscoveryRoute], port: Int = 5008, sdp: String) -> UnifiedSession {
        UnifiedSession(
            name: "Listed", sourceAddress: "192.168.1.50", multicastAddress: "239.2.2.2",
            port: port, ptpDomain: 3, sdp: sdp, routes: routes, nmosSenderId: nil)
    }
    let described = lines.joined(separator: "\r\n")
    let heard = try? SDPImport.parse(session([.sap, .nmos], sdp: described))
    checkEqual(heard?.name, "Listed", "the name it is listed under")
    check(heard?.multicastIP == "239.2.2.2" && heard?.port == 5008, "where it is listed")
    checkEqual(heard?.description, "Discovered over SAP + NMOS from 192.168.1.50", "who found it")
    check(
        heard?.encoding == "L16" && heard?.sampleRate == 96000 && heard?.numChannels == 6 && heard?.ttl == 15,
        "the format and the TTL it describes")
    check(heard?.ptpDomain == 3, "the domain it is listed with")
    var why: SDPParseError?
    do { _ = try SDPImport.parse(session([.rtsp], sdp: "")) } catch { why = error as? SDPParseError }
    check(why == .emptyContent, "nothing says what it is without a description")
    do { _ = try SDPImport.parse(session([.sap], port: 70000, sdp: described)) } catch { why = error as? SDPParseError }
    check(why == .invalidPort(70000), "a port that is none")
    do { _ = try SDPImport.parse(session([.sap], sdp: head + video)) } catch { why = error as? SDPParseError }
    check(why == .noAudioMediaSection, "a description that is refused says why")
}
