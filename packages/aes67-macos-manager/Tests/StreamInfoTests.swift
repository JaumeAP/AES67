//
// StreamInfoTests.swift
// AES67 Manager
//
// Which streams can be added, and what a saved list gives back.
//

import Foundation

private func refusal(channels: UInt16, sampleRate: UInt32 = 48000, used: Int = 0) -> AddStreamResult? {
    AddStreamResult.refusal(numChannels: channels, sampleRate: sampleRate,
                            deviceRate: 48000, channelsUsed: used)
}

private func saved(_ name: String, channels: UInt16) -> (StreamConfig, ChannelMappingInfo) {
    let id = UUID()
    return (StreamConfig(id: id.uuidString, name: name, multicastIP: "239.1.1.1", port: 5004,
                         encoding: "L24", sampleRate: 48000, numChannels: channels,
                         payloadType: 97, ptpDomain: 5),
            ChannelMappingInfo(streamID: id, streamName: name, streamChannelCount: channels,
                               deviceChannelStart: 0, deviceChannelCount: channels))
}

func runStreamInfoTests() {
    check(refusal(channels: 8) == nil, "a stream that fits")
    check(refusal(channels: 9, sampleRate: 96000, used: 120) == .channelLimitExceeded,
          "no room, before asking for another sample rate")
    check(refusal(channels: 2, sampleRate: 96000)
              == .sampleRateMismatch(streamRate: 96000, deviceRate: 48000), "another sample rate")
    check(refusal(channels: 8, used: 120) == nil, "the last channels")
    check(refusal(channels: 9, used: 120) == .channelLimitExceeded, "one channel too many")

    // A list saved by a version that took a stream without channels.
    let (empty, emptyMapping) = saved("Empty", channels: 0)
    let (whole, wholeMapping) = saved("Whole", channels: 8)
    let list = DriverConfiguration(streams: [empty, whole], mappings: [emptyMapping, wholeMapping])
    check(list.loadedStreams.map(\.name) == ["Whole"], "a saved stream without channels is left out")
    check(list.loadedStreams.first?.mapping?.streamID.uuidString == whole.id, "with its own mapping")
    check(list.loadedStreams.first?.ptpDomain == 5, "and its domain")

    // The TTL outlives a restart, and a list saved without one still loads.
    var stream = StreamInfo(id: UUID(), name: "Far", multicastIP: "239.1.1.1", port: 5004,
                            encoding: "L24", sampleRate: 48000, numChannels: 2)
    stream.ttl = 7
    let written = try? JSONEncoder().encode(DriverConfiguration(streams: [StreamConfig(stream)]))
    let read = written.flatMap { try? JSONDecoder().decode(DriverConfiguration.self, from: $0) }
    check(read?.loadedStreams.first?.ttl == 7, "the TTL is kept")
    check(list.loadedStreams.first?.ttl == 32, "the default when none was saved")

    // Written in the views as "first-last", in UInt16 until now.
    check(emptyMapping.lastDeviceChannel == -1, "no channels end before the first")
    check(wholeMapping.lastDeviceChannel == 7, "the last of eight")
    var high = wholeMapping
    high.deviceChannelStart = 65535
    check(high.lastDeviceChannel == 65542, "past what UInt16 holds")
    check(emptyMapping.lastStreamChannel == -1 && wholeMapping.lastStreamChannel == 7,
          "the same for the channels of the stream")
}
