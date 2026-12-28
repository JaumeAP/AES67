//
// StreamListView.swift
// AES67 Manager - Build #15
// Sidebar list of active streams with SDP drag-and-drop support and audio level indicators
//

import SwiftUI
import UniformTypeIdentifiers
import AppKit

struct StreamListView: View {
    @EnvironmentObject var driverManager: DriverManager
    @Binding var selectedStream: StreamInfo?

    @State private var showingErrorAlert = false
    @State private var errorMessage = ""
    @State private var showingSuccessAlert = false
    @State private var successMessage = ""

    // Confirmation dialog for removal
    @State private var streamToRemove: StreamInfo?
    @State private var showingRemoveConfirmation = false

    // Sample rate mismatch handling for SDP imports
    @State private var showingSampleRateMismatchAlert = false
    @State private var pendingSDPImport: ParsedSDPInfo?

    var body: some View {
        ZStack {
        List(selection: $selectedStream) {
            Section("Active Streams (\(driverManager.streams.count))") {
                ForEach(driverManager.streams) { stream in
                    StreamRowView(stream: stream)
                        .tag(stream)
                        .contextMenu {
                            Button("Remove Stream", role: .destructive) {
                                streamToRemove = stream
                                showingRemoveConfirmation = true
                            }

                            Button("Export SDP...") {
                                driverManager.exportSDP(for: stream)
                            }

                            Divider()

                            Button("View Details") {
                                selectedStream = stream
                            }
                        }
                }
            }

            Section("Statistics") {
                HStack {
                    Text("Total Channels")
                    Spacer()
                    Text("\(driverManager.totalChannelsUsed)/128")
                        .foregroundColor(.secondary)
                }

                HStack {
                    Text("Available")
                    Spacer()
                    Text("\(128 - driverManager.totalChannelsUsed)")
                        .foregroundColor(.secondary)
                }
            }
        }
        .listStyle(.sidebar)
        .onDrop(of: [.plainText, .fileURL], delegate: StreamListSDPDropDelegate(
            onDrop: { providers in
                _ = handleSDPDrops(providers: providers)
                return true
            }
        ))
        .toolbar {
            ToolbarItem {
                PTPDiagnosticButton()
            }
        }
        .alert("Import Error", isPresented: $showingErrorAlert) {
            Button("OK", role: .cancel) { }
        } message: {
            Text(errorMessage)
        }
        .alert("Stream Imported", isPresented: $showingSuccessAlert) {
            Button("OK", role: .cancel) { }
        } message: {
            Text(successMessage)
        }
        .confirmationDialog(
            "Remove Stream",
            isPresented: $showingRemoveConfirmation,
            presenting: streamToRemove
        ) { stream in
            Button("Remove \"\(stream.name)\"", role: .destructive) {
                driverManager.removeStream(stream)
                if selectedStream?.id == stream.id {
                    selectedStream = nil
                }
            }
            Button("Cancel", role: .cancel) { }
        } message: { stream in
            Text("Are you sure you want to remove \"\(stream.name)\"? This will stop receiving audio from this stream.")
        }

            // Sample rate mismatch overlay for SDP imports
            if showingSampleRateMismatchAlert, let pending = pendingSDPImport {
                Color.black.opacity(0.3)
                    .ignoresSafeArea()

                SampleRateMismatchAlert(
                    streamRate: pending.sampleRate,
                    deviceRate: driverManager.currentDeviceSampleRate,
                    onChangeDevice: {
                        handleChangeSampleRateForSDPImport()
                    },
                    onCancel: {
                        showingSampleRateMismatchAlert = false
                        pendingSDPImport = nil
                    }
                )
                .shadow(radius: 20)
                .transition(.scale.combined(with: .opacity))
            }
        }
        .animation(.easeInOut(duration: 0.2), value: showingSampleRateMismatchAlert)
    }

    // MARK: - Sample Rate Mismatch Handling for SDP Import

    private func handleChangeSampleRateForSDPImport() {
        guard let pending = pendingSDPImport else { return }
        showingSampleRateMismatchAlert = false
        pendingSDPImport = nil

        if driverManager.changeSampleRate(to: pending.sampleRate, for: pending.name) {
            add(pending)
        }
    }

    /// Adds a dropped stream and says what came of it, whichever it is.
    private func add(_ parsed: ParsedSDPInfo) {
        let result = driverManager.addStream(parsed)
        switch result {
        case .success:
            successMessage = "Added stream '\(parsed.name)' (\(parsed.numChannels) channels, \(formatSampleRate(parsed.sampleRate)))"
            showingSuccessAlert = true
        case .sampleRateMismatch:
            pendingSDPImport = parsed
            showingSampleRateMismatchAlert = true
        case .noChannels, .channelLimitExceeded:
            driverManager.explainRefusal(result, of: parsed.name)
        }
    }

    private func handleSDPDrops(providers: [NSItemProvider]) -> Bool {
        for provider in providers {
            if provider.hasItemConformingToTypeIdentifier(UTType.fileURL.identifier) {
                _ = provider.loadObject(ofClass: URL.self) { url, _ in
                    guard let fileURL = url else { return }

                    // Verify it's an SDP file
                    if fileURL.pathExtension.lowercased() == "sdp" {
                        Task {
                            await self.parseAndAddSDPFile(url: fileURL)
                        }
                    }
                }
            } else if provider.hasItemConformingToTypeIdentifier(UTType.plainText.identifier) {
                _ = provider.loadObject(ofClass: NSString.self) { string, _ in
                    guard let sdpContent = string as? String else { return }

                    Task {
                        await self.parseAndAddSDPContent(content: sdpContent)
                    }
                }
            }
        }

        return true
    }

    private func parseAndAddSDPFile(url: URL) async {
        do {
            // Read file content
            let sdpContent = try String(contentsOf: url, encoding: .utf8)

            // Use filename as fallback stream name
            let fileName = url.deletingPathExtension().lastPathComponent
            await parseAndAddSDPContent(content: sdpContent, fallbackName: fileName)
        } catch {
            await showError("Error reading SDP file: \(error.localizedDescription)")
        }
    }

    private func parseAndAddSDPContent(content: String, fallbackName: String? = nil) async {
        do {
            let parsed = try SDPImport.parse(content, fallbackName: fallbackName)
            await MainActor.run { add(parsed) }
        } catch let error as SDPParseError {
            await showError(error.localizedDescription)
        } catch {
            await showError("Failed to parse SDP: \(error.localizedDescription)")
        }
    }

    // MARK: - UI Helpers

    private func showError(_ message: String) async {
        await MainActor.run {
            errorMessage = message
            showingErrorAlert = true
        }
    }

    private func formatSampleRate(_ rate: UInt32) -> String {
        if rate >= 1000 {
            return "\(rate / 1000)kHz"
        }
        return "\(rate)Hz"
    }
}

// Define the drop delegate to handle SDP file drops (local to StreamListView)
fileprivate struct StreamListSDPDropDelegate: DropDelegate {
    let onDrop: ([NSItemProvider]) -> Bool

    func performDrop(info: DropInfo) -> Bool {
        let providers: [NSItemProvider] = info.itemProviders(for: [.plainText, .fileURL])
        return onDrop(providers)
    }
}

struct PTPDiagnosticButton: View {
    @EnvironmentObject var driverManager: DriverManager
    @State private var showingDiagnostic = false

    var body: some View {
        Button("PTP Diagnostics") {
            showingDiagnostic = true
        }
        .sheet(isPresented: $showingDiagnostic) {
            PTPDiagnosticView()
                .environmentObject(driverManager)
        }
    }
}

struct StreamRowView: View {
    let stream: StreamInfo
    @State private var hasSignal = false

    var body: some View {
        VStack(alignment: .leading, spacing: 4) {
            HStack {
                Image(systemName: stream.isConnected ? "antenna.radiowaves.left.and.right" : "antenna.radiowaves.left.and.right.slash")
                    .foregroundColor(stream.isConnected ? .green : .orange)
                    .font(.caption)

                Text(stream.name)
                    .font(.headline)

                Spacer()

                // Signal present indicator (green dot)
                if stream.isConnected {
                    Circle()
                        .fill(hasSignal ? Color.green : Color.gray.opacity(0.3))
                        .frame(width: 6, height: 6)
                        .shadow(color: hasSignal ? Color.green.opacity(0.5) : .clear, radius: 2)
                        .help(hasSignal ? "Audio signal detected" : "No audio signal")
                }
            }

            HStack(spacing: 4) {
                Text("\(stream.numChannels)ch")
                Text("\u{00B7}")
                Text("\(formatSampleRate(stream.sampleRate))")
                Text("\u{00B7}")
                Text(stream.encoding)

                Spacer()

                // Mini level indicator for first 2 channels
                if stream.isConnected && hasSignal {
                    MiniLevelIndicator()
                }
            }
            .font(.caption)
            .foregroundColor(.secondary)

            if let mapping = stream.mapping {
                Text("Channels \(mapping.deviceChannelStart)-\(mapping.lastDeviceChannel)")
                    .font(.caption2)
                    .foregroundColor(.secondary)
            }
        }
        .padding(.vertical, 4)
        .onAppear {
            startSignalUpdates()
        }
    }

    private func formatSampleRate(_ rate: UInt32) -> String {
        if rate >= 1000 {
            return "\(rate / 1000)kHz"
        }
        return "\(rate)Hz"
    }

    private func startSignalUpdates() {
        // Show signal based on connection state
        // Real implementation would query driver for actual audio levels
        hasSignal = stream.isConnected
    }

}

/// Mini level indicator for sidebar stream rows
/// Shows a static green bar when connected (real data would come from driver)
struct MiniLevelIndicator: View {
    var body: some View {
        HStack(spacing: 1) {
            ForEach(0..<2, id: \.self) { _ in
                RoundedRectangle(cornerRadius: 1)
                    .fill(Color.green.opacity(0.6))
                    .frame(width: 12, height: 4)
            }
        }
    }
}
