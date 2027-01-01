//
// StreamInfo.swift
// AES67 Manager - Build #15
// Data models for streams, mappings, and audio levels
//

import Foundation

struct StreamInfo: Identifiable, Hashable {
    let id: UUID
    var name: String
    var description: String?

    // Network
    var multicastIP: String
    var port: UInt16
    var sourceIP: String?
    var ttl: UInt8 = 32

    // Audio format
    var encoding: String  // "L16" or "L24"
    var sampleRate: UInt32
    var numChannels: UInt16
    var payloadType: UInt8 = 97

    // PTP
    var ptpDomain: Int = 0

    // Direction
    var direction: String = "recvonly"  // "recvonly", "sendonly", "sendrecv"

    // Status
    var isActive: Bool = true
    var isConnected: Bool = false
    var startTime: Date?

    // Mapping
    var mapping: ChannelMappingInfo?

    // Statistics
    var statistics: StreamStatistics?

    func hash(into hasher: inout Hasher) {
        hasher.combine(id)
    }

    static func == (lhs: StreamInfo, rhs: StreamInfo) -> Bool {
        lhs.id == rhs.id
    }
}

struct ChannelMappingInfo: Codable {
    var streamID: UUID
    var streamName: String
    var streamChannelCount: UInt16
    var streamChannelOffset: UInt16 = 0
    var deviceChannelStart: UInt16
    var deviceChannelCount: UInt16

    /// The last channel it takes, to be shown. As Int, because the sum of two
    /// UInt16 less one traps when there are no channels, or too many.
    var lastDeviceChannel: Int { Int(deviceChannelStart) + Int(deviceChannelCount) - 1 }
    var lastStreamChannel: Int { Int(streamChannelOffset) + Int(streamChannelCount) - 1 }
}

/// What came of asking to add a stream.
enum AddStreamResult: Equatable {
    case success
    case sampleRateMismatch(streamRate: UInt32, deviceRate: Double)
    case channelLimitExceeded

    /// Why a stream cannot be added to a device at `deviceRate` that has
    /// `channelsUsed` taken, or nil when it can.
    static func refusal(
        numChannels: UInt16, sampleRate: UInt32, deviceRate: Double,
        channelsUsed: Int
    ) -> AddStreamResult? {
        // The channels first: the device's rate is not to be changed for a
        // stream that does not fit.
        if channelsUsed + Int(numChannels) > 128 { return .channelLimitExceeded }
        if sampleRate != UInt32(deviceRate) {
            return .sampleRateMismatch(streamRate: sampleRate, deviceRate: deviceRate)
        }
        return nil
    }
}

struct StreamStatistics {
    var packetsReceived: UInt64 = 0
    var packetsLost: UInt64 = 0
    var lossPercentage: Double = 0.0
    var bytesReceived: UInt64 = 0
    var bytesSent: UInt64 = 0
    var underruns: UInt64 = 0
    var overruns: UInt64 = 0
    var malformedPackets: UInt64 = 0
}

// MARK: - Audio Level Data

/// Represents audio level information for a single channel
struct ChannelLevelInfo: Identifiable {
    let id: Int  // Channel index (0-based)
    var level: Float  // Current level (0.0 to 1.0, linear scale)
    var peak: Float  // Peak hold level (0.0 to 1.0)
    var levelDB: Float  // Level in dB (typically -60 to 0)

    /// Threshold for "signal present" detection (-60dB)
    static let signalPresentThresholdDB: Float = -60.0

    /// Returns true if signal is present (above -60dB)
    var hasSignal: Bool {
        return levelDB > Self.signalPresentThresholdDB
    }

    /// Converts dB value to linear (0.0 to 1.0) for display
    static func dbToLinear(_ db: Float) -> Float {
        // Map -60dB to 0dB onto 0.0 to 1.0
        let clampedDB = max(-60.0, min(0.0, db))
        return (clampedDB + 60.0) / 60.0
    }

    /// Converts linear (0.0 to 1.0) to dB
    static func linearToDB(_ linear: Float) -> Float {
        guard linear > 0 else { return -60.0 }
        return max(-60.0, 20.0 * log10(linear))
    }
}

/// Audio level data for a stream
struct StreamAudioLevels {
    var channelLevels: [ChannelLevelInfo]
    var lastUpdate: Date

    /// Returns true if any channel has signal above -60dB
    var hasAnySignal: Bool {
        return channelLevels.contains { $0.hasSignal }
    }

    /// Returns the number of channels with active signal
    var activeChannelCount: Int {
        return channelLevels.filter { $0.hasSignal }.count
    }

    /// Creates silent placeholder data for when no real driver data is available
    static func silentData(channelCount: Int, isConnected: Bool) -> StreamAudioLevels {
        var levels: [ChannelLevelInfo] = []
        for i in 0..<channelCount {
            levels.append(
                ChannelLevelInfo(
                    id: i,
                    level: 0,
                    peak: 0,
                    levelDB: -60.0
                ))
        }
        return StreamAudioLevels(channelLevels: levels, lastUpdate: Date())
    }

    /// Creates mock data for UI testing
    static func mockData(channelCount: Int) -> StreamAudioLevels {
        var levels: [ChannelLevelInfo] = []
        for i in 0..<channelCount {
            // Generate varying mock levels
            let baseLevel = Float.random(in: 0.1...0.8)
            let variation = Float.random(in: -0.1...0.1)
            let level = max(0, min(1, baseLevel + variation))
            let peakLevel = min(1.0, level + Float.random(in: 0.05...0.15))
            let levelDB = ChannelLevelInfo.linearToDB(level)

            levels.append(
                ChannelLevelInfo(
                    id: i,
                    level: level,
                    peak: peakLevel,
                    levelDB: levelDB
                ))
        }
        return StreamAudioLevels(channelLevels: levels, lastUpdate: Date())
    }
}

// MARK: - Example Data for Previews

extension StreamInfo {
    static var example: StreamInfo {
        StreamInfo(
            id: UUID(),
            name: "Riedel Artist Panel 1",
            description: "Intercom system - 8 channels",
            multicastIP: "239.0.0.1",
            port: 5004,
            sourceIP: "192.168.1.100",
            encoding: "L24",
            sampleRate: 48000,
            numChannels: 8,
            ptpDomain: 0,
            direction: "recvonly",
            isConnected: true,
            startTime: Date(),
            mapping: ChannelMappingInfo(
                streamID: UUID(),
                streamName: "Riedel Artist Panel 1",
                streamChannelCount: 8,
                deviceChannelStart: 0,
                deviceChannelCount: 8
            ),
            statistics: StreamStatistics(
                packetsReceived: 150000,
                packetsLost: 12,
                lossPercentage: 0.008,
                bytesReceived: 36_000_000,
                underruns: 0,
                overruns: 0
            )
        )
    }
}

// MARK: - Codable Configuration

struct DriverConfiguration: Codable {
    var version: String = "1.0.7"
    var streams: [StreamConfig] = []
    var mappings: [ChannelMappingInfo] = []

    /// The streams of a saved list. One without channels is left out: earlier
    /// versions could save it, there is nothing to show of it, and it would
    /// not be added today.
    var loadedStreams: [StreamInfo] {
        streams.filter { $0.numChannels > 0 }.map { saved in
            let id = UUID(uuidString: saved.id) ?? UUID()
            return StreamInfo(
                id: id,
                name: saved.name,
                description: saved.description,
                multicastIP: saved.multicastIP,
                port: saved.port,
                ttl: saved.ttl ?? 32,
                encoding: saved.encoding,
                sampleRate: saved.sampleRate,
                numChannels: saved.numChannels,
                payloadType: saved.payloadType,
                ptpDomain: saved.ptpDomain,
                mapping: mappings.first { $0.streamID == id }
            )
        }
    }
}

struct StreamConfig: Codable {
    var id: String
    var name: String
    var description: String?
    var multicastIP: String
    var port: UInt16
    var encoding: String
    var sampleRate: UInt32
    var numChannels: UInt16
    var payloadType: UInt8
    var ptpDomain: Int
    /// Not in a list saved by an earlier version.
    var ttl: UInt8?
}

extension StreamConfig {
    /// What config.json holds of a stream.
    init(_ stream: StreamInfo) {
        self.init(
            id: stream.id.uuidString, name: stream.name, description: stream.description,
            multicastIP: stream.multicastIP, port: stream.port, encoding: stream.encoding,
            sampleRate: stream.sampleRate, numChannels: stream.numChannels,
            payloadType: stream.payloadType, ptpDomain: stream.ptpDomain, ttl: stream.ttl)
    }
}
