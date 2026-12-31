//
// SDPLinesTests.swift
// AES67 Manager
//
// Which audio of a description is the stream. The descriptions are those of
// "The stream is the first audio media that can be opened" and the cases after
// it in packages/aes67-core/Tests/TestSDPStandards.cpp: the driver and the app
// have to take the same one.
//

import Foundation

func runSDPLinesTests() {
    let head = "v=0\r\no=- 1 1 IN IP4 192.168.1.10\r\ns=Stage\r\nc=IN IP4 239.69.0.1/32\r\nt=0 0\r\n"
    let audio = "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/48000/8\r\n"
    let usable = "m=audio 5010 RTP/AVP 97\r\na=rtpmap:97 L24/48000/2\r\n"

    for (media, what) in [
        ("m=audio 0 RTP/AVP 96\r\na=rtpmap:96 L24/48000/8\r\n" + usable, "port zero"),
        ("m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 opus/48000/2\r\n" + usable, "another encoding"),
        ("m=audio 5004 RTP/AVP 0\r\n" + usable, "a payload type nothing explains"),
        ("m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/0/2\r\n" + usable, "a clock rate of nothing"),
        ("m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 AM824/48000/2\r\n" + usable, "AM824"),
        ("m=audio 5004 RTP/AVP 96\r\nc=IN IP6 FF15::101\r\na=rtpmap:96 L24/48000/8\r\n" + usable, "IPv6"),
        (audio + "a=inactive\r\n" + usable, "inactive"),
        ("a=inactive\r\n" + audio + usable + "a=recvonly\r\n", "inactive by the session"),
        (audio + "a=inactive\r\n" + "m=audio 0 RTP/AVP 96\r\n" + usable + audio, "two in a row"),
    ] {
        let lines = SDPLines(head + media)
        check(lines.port == 5010 && lines.format?.channels == 2, "not the first: \(what)")
        checkEqual(lines.address, "239.69.0.1", "its address: \(what)")
    }

    // What the driver refuses is malformed here too: numbers are digits only,
    // and an address is one of the family that the line states.
    let rtpmap = "a=rtpmap:96 L24/48000/8\r\n"
    for bad in ["c=IN IP4 239.1.1.999/32", "c=IN IP4 239.01.1.1", "c=IN IP4 239.1.1.1/+5",
                "c=IN IP4 239.1.1.1/32x", "c=IN IP4 239.1.1.1/32/2x", "c=IN IP4 239.1.1.1/32/2/2",
                "c=IN IP4 FF15::101", "c=IN IP6 239.1.1.1", "c=IN IP6 FF15::101/2/2", "c=IN IP6 FF15:::1",
                "c=IN IP4 a.b", "m=audio +5004 RTP/AVP 96", "m=audio 5004/x RTP/AVP 96",
                "m=audio 5004/2/2 RTP/AVP 96", "m=audio 5004 RTP/AVP +96", "a=rtpmap:+96 L24/48000/8",
                "a=rtpmap:96 L24/+48000/8", "a=rtpmap:96 L24/48000/+8", "a=rtpmap:96 L24//8",
                "t=0", "t=0 x", "a=ptime", "a=ptime:0", "a=ptime:1001", "a=ptime:x",
                "a=framecount:x", "a=framecount:-1", "a=framecount:4294967296",
                "a=source-filter: incl IN IP4 239.69.0.1", "a=source-filter: only IN IP4 * 192.168.1.1"] {
        let media = bad.hasPrefix("m=") ? bad + "\r\n" + rtpmap : audio + bad + "\r\n"
        check(SDPLines(head + media).malformed == bad, "refused as the driver does: \(bad)")
    }
    for good in ["c=IN IP4 239.1.1.1/32/2", "c=IN IP4 host.example", "c=IN IP6 FF15::101/2",
                 "c=IN IP6 ::ffff:192.168.1.1", "m=audio 5004/2 RTP/AVP 96", "t=0 0",
                 "a=ptime:0.125", "a=framecount:64-192", "a=source-filter: INCL IN IP4 * 192.168.1.1"] {
        let media = good.hasPrefix("m=") ? good + "\r\n" + rtpmap : audio + good + "\r\n"
        checkEqual(SDPLines(head + media).malformed, nil, "taken as the driver does: \(good)")
    }

    // v= and o= are the session's: after a media they open another one.
    for bad in ["v=1", "o=- 1 1 IN IP4", "o=- x 1 IN IP4 192.168.1.10", "o=- 1 1 IN IP4 192.168.1.999"] {
        checkEqual(SDPLines(bad + "\r\n" + head + audio).malformed, bad, "refused as the driver does: \(bad)")
    }

    // A description needs a name, which may be one space (RFC 4566 sec 5.3).
    let nameless = "v=0\r\nc=IN IP4 239.69.0.1/32\r\n"
    check(SDPLines(nameless + audio).problem == .missingSessionName, "no s=")
    check(SDPLines(nameless + "s=\r\n" + audio).problem == .missingSessionName, "an empty s=")
    check(SDPLines(nameless + "s= \r\n" + audio).problem == nil, "a name of one space")
    check(SDPLines(head + audio).problem == nil, "nothing wrong with it")

    // With none that can be opened, the first one is described.
    let inactive = SDPLines(head + audio + "a=inactive\r\n" + usable + "a=inactive\r\n")
    check(inactive.port == 5004, "all of them inactive")
    // A malformed media is a malformed description, not one to step over.
    for bad in ["m=audio 70000 RTP/AVP 96\r\na=rtpmap:96 L24/48000/8\r\n",
                "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/48000x/8\r\n",
                "m=audio 5004 RTP/AVP 96\r\nc=IN IP4\r\na=rtpmap:96 L24/48000/8\r\n"] {
        let lines = SDPLines(head + bad + usable)
        check(lines.malformed != nil && lines.port != 5010, "malformed: \(bad)")
    }
    // One only another receiver could open is still described.
    for media in ["m=audio 5006 RTP/AVP 96\r\na=rtpmap:96 AM824/48000/2\r\n",
                  "m=audio 5006 RTP/AVP 96\r\nc=IN IP6 FF15::101\r\na=rtpmap:96 L24/48000/2\r\n"] {
        let lines = SDPLines(head + audio + "a=inactive\r\n" + media + "m=audio 0 RTP/AVP 10\r\n")
        check(lines.port == 5006, "after an inactive one: \(media)")
    }
    let foreign = "RTP/AVP 96\r\na=rtpmap:96 AM824/48000/2\r\n"
    check(SDPLines(head + "m=audio 5006 " + foreign + "m=audio 5008 " + foreign).port == 5006,
          "the first of two that only another receiver could open")

    // A v= or an o= after a media opens another description.
    for opening in ["v=0\r\n", "o=- 2 1 IN IP4 192.168.1.99\r\n"] {
        let other = opening + "s=Other\r\nc=IN IP4 239.69.0.9/7\r\n" + usable
        let lines = SDPLines(head + audio + "a=inactive\r\n" + other)
        check(lines.port == 5004 && lines.address == "239.69.0.1" && lines.ttl == 32,
              "two descriptions: \(opening)")
    }

    // The payload type that the m= line names first is the stream's.
    let two = "a=rtpmap:97 L16/44100/2\r\na=rtpmap:96 l24/48000/8\r\n"
    let chosen = SDPLines(head + "m=audio 5004 RTP/AVP 96 97\r\n" + two)
    check(chosen.format == SDPAudioFormat(encoding: "L24", sampleRate: 48000, channels: 8),
          "two payload types, the first named")
    let swapped = SDPLines(head + "m=audio 5004 RTP/AVP 97 96\r\n" + two)
    check(swapped.format == SDPAudioFormat(encoding: "L16", sampleRate: 44100, channels: 2),
          "two payload types, the other way round")
    check(SDPLines(head + "m=audio 5004 RTP/AVP 96\r\na=rtpmap:96 L24/48000\r\n").format?.channels == 1,
          "one channel needs no number")
    check(SDPLines(head + "m=audio 5004 RTP/AVP 10\r\n").format
              == SDPAudioFormat(encoding: "L16", sampleRate: 44100, channels: 2),
          "a payload type that needs no rtpmap")
}
