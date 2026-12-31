//
// DriverManager+Streams.swift
// AES67 Manager
// Streams, their channel mapping, SDP files and the saved configuration
//

import Foundation
import SwiftUI

extension DriverManager {
    // MARK: - Stream Management

    /// Adds a stream, checking for sample rate compatibility
    /// Returns the result indicating success or the reason for failure, which
    /// the caller has to show: nothing else does.
    func addStream(name: String, multicastIP: String, port: UInt16,
                   numChannels: UInt16, sampleRate: UInt32, encoding: String,
                   ttl: UInt8 = 32, ptpDomain: Int, description: String? = nil) -> AddStreamResult {

        if let refusal = AddStreamResult.refusal(numChannels: numChannels, sampleRate: sampleRate,
                                                 deviceRate: currentDeviceSampleRate,
                                                 channelsUsed: totalChannelsUsed) {
            return refusal
        }

        let stream = StreamInfo(
            id: UUID(),
            name: name,
            description: description,
            multicastIP: multicastIP,
            port: port,
            ttl: ttl,
            encoding: encoding,
            sampleRate: sampleRate,
            numChannels: numChannels,
            ptpDomain: ptpDomain
        )

        // Auto-assign device channels
        let deviceChannelStart = UInt16(totalChannelsUsed)

        let mapping = ChannelMappingInfo(
            streamID: stream.id,
            streamName: name,
            streamChannelCount: numChannels,
            deviceChannelStart: deviceChannelStart,
            deviceChannelCount: numChannels
        )

        var newStream = stream
        newStream.mapping = mapping

        streams.append(newStream)
        updateTotalChannels()
        saveConfiguration()

        return .success
    }

    /// The same for what a description says: one that was imported or dropped,
    /// or that of a session of the list.
    func addStream(_ parsed: ParsedSDPInfo) -> AddStreamResult {
        addStream(name: parsed.name, multicastIP: parsed.multicastIP, port: parsed.port,
                  numChannels: parsed.numChannels, sampleRate: parsed.sampleRate,
                  encoding: parsed.encoding, ttl: parsed.ttl, ptpDomain: parsed.ptpDomain,
                  description: parsed.description)
    }

    /// Says in an alert why a stream was not added, for a caller that has no
    /// other place to say it. Nothing when it was added.
    func explainRefusal(_ result: AddStreamResult, of name: String) {
        switch result {
        case .success:
            break
        case .noChannels:
            showAlert(title: "Cannot add \(name)", message: "Its description says that it has no channels.")
        case .sampleRateMismatch(let streamRate, let deviceRate):
            showAlert(title: "Cannot add \(name)",
                      message: "It is at \(streamRate) Hz and the device at \(Int(deviceRate)) Hz. "
                             + "Change the sample rate of the device first.")
        case .channelLimitExceeded:
            showAlert(title: "Cannot add \(name)",
                      message: "With it the streams would have more than 128 channels.")
        }
    }

    /// Sets the device to the sample rate that `name` needs. False when it
    /// could not be, which an alert has then said.
    func changeSampleRate(to rate: UInt32, for name: String) -> Bool {
        if setDeviceSampleRate(Double(rate)) { return true }
        showAlert(title: "Cannot add \(name)", message: "The device could not be set to \(rate) Hz.")
        return false
    }

    func removeStream(_ stream: StreamInfo) {
        streams.removeAll { $0.id == stream.id }
        updateTotalChannels()
        saveConfiguration()
    }

    // MARK: - Channel Mapping

    func assignMapping(streamID: UUID, deviceChannelStart: UInt16, deviceChannelCount: UInt16) {
        guard let index = streams.firstIndex(where: { $0.id == streamID }) else { return }

        let mapping = ChannelMappingInfo(
            streamID: streamID,
            streamName: streams[index].name,
            streamChannelCount: streams[index].numChannels,
            deviceChannelStart: deviceChannelStart,
            deviceChannelCount: deviceChannelCount
        )

        streams[index].mapping = mapping
        saveConfiguration()
    }

    func clearMapping(streamID: UUID) {
        guard let index = streams.firstIndex(where: { $0.id == streamID }) else { return }
        streams[index].mapping = nil
        saveConfiguration()
    }

    // MARK: - SDP Import/Export

    func importSDPFile() {
        let panel = NSOpenPanel()
        panel.allowedContentTypes = [.init(filenameExtension: "sdp")!]
        panel.allowsMultipleSelection = false
        panel.message = "Select an SDP file to import"

        panel.begin { response in
            if response == .OK, let url = panel.url {
                self.parseSDP(from: url)
            }
        }
    }

    /// Imports an SDP file directly from a URL (used for drag-and-drop)
    func importSDPFromURL(_ url: URL) {
        parseSDP(from: url)
    }

    func exportSDP(for stream: StreamInfo) {
        let panel = NSSavePanel()
        panel.allowedContentTypes = [.init(filenameExtension: "sdp")!]
        panel.nameFieldStringValue = "\(stream.name).sdp"
        panel.message = "Export SDP file"

        panel.begin { response in
            if response == .OK, let url = panel.url {
                self.generateSDP(for: stream, to: url)
            }
        }
    }

    /// Reads an SDP file and adds the stream, or says why it was not added.
    private func parseSDP(from url: URL) {
        let file = url.lastPathComponent
        do {
            let parsed = try SDPImport.parse(String(contentsOf: url, encoding: .utf8),
                                             fallbackName: url.deletingPathExtension().lastPathComponent)
            explainRefusal(addStream(parsed), of: parsed.name)
        } catch {
            showAlert(title: "Cannot import \(file)", message: error.localizedDescription)
        }
    }

    private func generateSDP(for stream: StreamInfo, to url: URL) {
        var sdp = "v=0\n"
        sdp += "o=- \(Int(Date().timeIntervalSince1970)) 1 IN IP4 127.0.0.1\n"
        sdp += "s=\(stream.name)\n"
        sdp += "c=IN IP4 \(stream.multicastIP)/\(stream.ttl)\n"
        sdp += "t=0 0\n"
        sdp += "m=audio \(stream.port) RTP/AVP \(stream.payloadType)\n"
        sdp += "a=rtpmap:\(stream.payloadType) \(stream.encoding)/\(stream.sampleRate)/\(stream.numChannels)\n"
        sdp += "a=ptime:1\n"

        do {
            try sdp.write(to: url, atomically: true, encoding: .utf8)
        } catch {
            print("Failed to export SDP: \(error)")
        }
    }

    // MARK: - Configuration Persistence

    func loadConfiguration() {
        guard FileManager.default.fileExists(atPath: configURL.path) else { return }

        do {
            let data = try Data(contentsOf: configURL)
            let config = try JSONDecoder().decode(DriverConfiguration.self, from: data)

            streams = config.loadedStreams
            updateTotalChannels()
        } catch {
            print("Failed to load configuration: \(error)")
        }
    }

    private func saveConfiguration() {
        // Create config directory if needed
        let configDir = configURL.deletingLastPathComponent()
        try? FileManager.default.createDirectory(at: configDir, withIntermediateDirectories: true)

        let config = DriverConfiguration(
            streams: streams.map { stream in
                StreamConfig(
                    id: stream.id.uuidString,
                    name: stream.name,
                    description: stream.description,
                    multicastIP: stream.multicastIP,
                    port: stream.port,
                    encoding: stream.encoding,
                    sampleRate: stream.sampleRate,
                    numChannels: stream.numChannels,
                    payloadType: stream.payloadType,
                    ptpDomain: stream.ptpDomain
                )
            },
            mappings: streams.compactMap { $0.mapping }
        )

        do {
            let encoder = JSONEncoder()
            encoder.outputFormatting = .prettyPrinted
            let data = try encoder.encode(config)
            try data.write(to: configURL, options: .atomic)
        } catch {
            print("Failed to save configuration: \(error)")
        }
    }

    private func updateTotalChannels() {
        totalChannelsUsed = streams.reduce(0) { $0 + Int($1.numChannels) }
    }
}
