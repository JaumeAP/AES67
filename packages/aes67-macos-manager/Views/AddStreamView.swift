//
// AddStreamView.swift
// AES67 Manager
// Sheet for adding new streams manually with sample rate mismatch handling
//

import SwiftUI

// MARK: - Sample Rate Mismatch Alert View

struct SampleRateMismatchAlert: View {
    let streamRate: UInt32
    let deviceRate: Double
    let onChangeDevice: () -> Void
    let onCancel: () -> Void

    var body: some View {
        VStack(spacing: 16) {
            // Warning icon
            Image(systemName: "exclamationmark.triangle.fill")
                .font(.system(size: 48))
                .foregroundColor(.orange)

            // Title
            Text("Sample Rate Mismatch")
                .font(.headline)

            // Description
            Text(
                "The stream uses **\(formatRate(Double(streamRate)))** but the device is set to **\(formatRate(deviceRate))**."
            )
            .multilineTextAlignment(.center)
            .foregroundColor(.secondary)

            // Additional info
            Text("Streams must match the device sample rate for proper audio playback.")
                .font(.caption)
                .multilineTextAlignment(.center)
                .foregroundColor(.secondary)
                .padding(.horizontal)

            Divider()
                .padding(.vertical, 8)

            // Action buttons
            VStack(spacing: 12) {
                Button(action: onChangeDevice) {
                    HStack {
                        Image(systemName: "arrow.triangle.2.circlepath")
                        Text("Change Device to \(formatRate(Double(streamRate)))")
                    }
                    .frame(maxWidth: .infinity)
                }
                .buttonStyle(.borderedProminent)
                .controlSize(.large)

                Button(action: onCancel) {
                    Text("Cancel")
                        .frame(maxWidth: .infinity)
                }
                .buttonStyle(.bordered)
                .controlSize(.regular)
            }
        }
        .padding(24)
        .frame(width: 320)
        .background(Color(nsColor: .windowBackgroundColor))
        .cornerRadius(12)
    }

    private func formatRate(_ rate: Double) -> String {
        if rate >= 1000 {
            let khz = rate / 1000.0
            if khz.truncatingRemainder(dividingBy: 1) == 0 {
                return "\(Int(khz)) kHz"
            } else {
                return String(format: "%.1f kHz", khz)
            }
        }
        return "\(Int(rate)) Hz"
    }
}

// MARK: - The Question for a Description

/// Asks what to do about `pending`, a stream that a description gave and that
/// is at another sample rate than the device. Changes the device and hands it
/// to `add` again, or forgets it.
private struct SampleRateQuestion: ViewModifier {
    @EnvironmentObject var driverManager: DriverManager
    @Binding var pending: ParsedSDPInfo?
    let add: (ParsedSDPInfo) -> Void

    func body(content: Content) -> some View {
        ZStack {
            content

            if let stream = pending {
                Color.black.opacity(0.3)
                    .ignoresSafeArea()

                SampleRateMismatchAlert(
                    streamRate: stream.sampleRate,
                    deviceRate: driverManager.currentDeviceSampleRate,
                    onChangeDevice: {
                        pending = nil
                        if driverManager.changeSampleRate(to: stream.sampleRate, for: stream.name) {
                            add(stream)
                        }
                    },
                    onCancel: { pending = nil }
                )
                .shadow(radius: 20)
                .transition(.scale.combined(with: .opacity))
            }
        }
        .animation(.easeInOut(duration: 0.2), value: pending != nil)
    }
}

extension View {
    func sampleRateQuestion(
        _ pending: Binding<ParsedSDPInfo?>,
        add: @escaping (ParsedSDPInfo) -> Void
    ) -> some View {
        modifier(SampleRateQuestion(pending: pending, add: add))
    }
}

// MARK: - Add Stream View

struct AddStreamView: View {
    @EnvironmentObject var driverManager: DriverManager
    @Environment(\.dismiss) var dismiss

    @State private var streamName = ""
    @State private var streamDescription = ""
    @State private var multicastIP = "239.0.0.1"
    @State private var port = "5004"
    @State private var numChannels = 8
    @State private var sampleRate = 48000
    @State private var encoding = "L24"
    @State private var ttl = 32
    @State private var ptpDomain = 0
    @State private var showMismatchAlert = false

    let sampleRates = [44100, 48000, 88200, 96000, 176400, 192000]
    let encodings = ["L16", "L24"]

    var body: some View {
        ZStack {
            // Main content
            VStack(spacing: 0) {
                // Header
                HStack {
                    Text("Add AES67 Stream")
                        .font(.title2)
                        .fontWeight(.bold)
                    Spacer()
                    Button("Cancel") {
                        dismiss()
                    }
                }
                .padding()

                // "Add Stream" only ever creates a receive (RX) stream —
                // under a transmit-only profile (DAC3202: no network input
                // to receive from), that's not something the driver will
                // accept. Warn before the user fills in a form the driver
                // will reject rather than let canAddStream() be the first
                // place they find out.
                if driverManager.activeCompatibilityProfile.direction == .transmitOnly {
                    Label(
                        "\(driverManager.activeCompatibilityProfile.name) is transmit-only — this driver can't receive from it. Switch the compatibility profile to add a receive stream.",
                        systemImage: "exclamationmark.triangle.fill"
                    )
                    .font(.caption)
                    .foregroundColor(.orange)
                    .padding(.horizontal)
                    .padding(.top, 4)
                }

                Divider()

                // Form
                Form {
                    Section("Stream Information") {
                        TextField("Stream Name", text: $streamName)
                            .textFieldStyle(.roundedBorder)

                        TextField("Description (optional)", text: $streamDescription)
                            .textFieldStyle(.roundedBorder)
                    }

                    Section("Network") {
                        TextField("Multicast IP", text: $multicastIP)
                            .textFieldStyle(.roundedBorder)

                        if let ipError = multicastIPError {
                            Text(ipError)
                                .font(.caption)
                                .foregroundColor(.red)
                        }

                        TextField("Port", text: $port)
                            .textFieldStyle(.roundedBorder)
                            .frame(width: 100)

                        if let portError = portError {
                            Text(portError)
                                .font(.caption)
                                .foregroundColor(.red)
                        }

                        HStack {
                            Text("TTL")
                            Spacer()
                            Stepper("\(ttl)", value: $ttl, in: 1...255)
                                .frame(width: 120)
                        }
                    }

                    Section("Audio Format") {
                        HStack {
                            Text("Channels")
                            Spacer()
                            Stepper("\(numChannels)", value: $numChannels, in: 1...128)
                                .frame(width: 120)
                        }

                        HStack {
                            Text("Sample Rate")
                            Spacer()
                            // Only the rates the active profile accepts — a
                            // stream at any other rate would be refused by
                            // the driver anyway, so offering it here would
                            // just be a longer route to the same rejection.
                            Picker("", selection: $sampleRate) {
                                ForEach(
                                    sampleRates.filter {
                                        driverManager.activeCompatibilityProfile
                                            .allowedSampleRates.contains($0)
                                    }, id: \.self
                                ) { rate in
                                    HStack {
                                        Text("\(rate) Hz")
                                        if rate != Int(driverManager.currentDeviceSampleRate) {
                                            Image(systemName: "exclamationmark.circle")
                                                .foregroundColor(.orange)
                                        }
                                    }
                                    .tag(rate)
                                }
                            }
                            .pickerStyle(.menu)
                            .frame(width: 150)
                        }

                        // Sample rate warning indicator
                        if sampleRate != Int(driverManager.currentDeviceSampleRate) {
                            HStack(spacing: 8) {
                                Image(systemName: "exclamationmark.triangle.fill")
                                    .foregroundColor(.orange)
                                VStack(alignment: .leading, spacing: 2) {
                                    Text("Sample rate differs from device")
                                        .font(.caption)
                                        .foregroundColor(.orange)
                                    Text(
                                        "Device is set to \(DriverManager.formatSampleRate(driverManager.currentDeviceSampleRate))"
                                    )
                                    .font(.caption2)
                                    .foregroundColor(.secondary)
                                }
                            }
                            .padding(.vertical, 4)
                        }

                        HStack {
                            Text("Encoding")
                            Spacer()
                            Picker("", selection: $encoding) {
                                ForEach(encodings, id: \.self) { enc in
                                    Text(enc).tag(enc)
                                }
                            }
                            .pickerStyle(.segmented)
                            .frame(width: 150)
                        }
                    }

                    Section("Synchronisation") {
                        HStack {
                            Text("PTP Domain")
                            Spacer()
                            // Locked to the active compatibility profile's
                            // fixed domain (AES67's mandatory configuration
                            // is domain 0) — free 0...127 for profiles that
                            // don't pin one (RAVENNA, Dante, ST 2110-30,
                            // CP850, CP950/CP950A, DAC3202, DMA). See
                            // DriverManager's CompatibilityProfileOption.
                            if driverManager.activeCompatibilityProfile.domainIsFixed {
                                Text(
                                    "\(driverManager.activeCompatibilityProfile.fixedDomain) (fixed by \(driverManager.activeCompatibilityProfile.name))"
                                )
                                .foregroundColor(.secondary)
                                .onAppear {
                                    ptpDomain = driverManager.activeCompatibilityProfile.fixedDomain
                                }
                            } else {
                                // Pre-filled with the profile's factory
                                // default (e.g. 109 for the Dolby Atmos
                                // Connect family) when it has one, but never
                                // locked to it — installers routinely pick
                                // a different domain per auditorium (109,
                                // 110, 111, 112, ... across multiple
                                // screens on one network), so this stays a
                                // starting point, freely editable 0...127.
                                Stepper("\(ptpDomain)", value: $ptpDomain, in: 0...127)
                                    .frame(width: 120)
                                    .onAppear {
                                        let recommended = driverManager.activeCompatibilityProfile.recommendedPtpDomain
                                        if recommended >= 0 {
                                            ptpDomain = recommended
                                        }
                                    }
                            }
                        }
                    }

                    Section("Channel Mapping") {
                        HStack {
                            Text("Current device sample rate:")
                                .font(.caption)
                                .foregroundColor(.secondary)
                            Spacer()
                            Text(DriverManager.formatSampleRate(driverManager.currentDeviceSampleRate))
                                .font(.caption)
                                .fontWeight(.medium)
                        }

                        Text("Stream will be mapped to first available device channels")
                            .font(.caption)
                            .foregroundColor(.secondary)

                        if driverManager.totalChannelsUsed + numChannels > 128 {
                            Label("Not enough channels available", systemImage: "exclamationmark.triangle.fill")
                                .foregroundColor(.orange)
                                .font(.caption)
                        }
                    }
                }
                .formStyle(.grouped)
                .scrollContentBackground(.hidden)

                Divider()

                // Footer
                HStack {
                    if let reason = validationFailureReason {
                        Text(reason)
                            .font(.caption)
                            .foregroundColor(.secondary)
                    }

                    Spacer()
                    Button("Cancel") {
                        dismiss()
                    }
                    .keyboardShortcut(.cancelAction)

                    Button("Add Stream") {
                        addStream()
                    }
                    .buttonStyle(.borderedProminent)
                    .keyboardShortcut(.defaultAction)
                    .disabled(!isValid)
                }
                .padding()
            }
            .frame(width: 500, height: 650)
            .blur(radius: showMismatchAlert ? 2 : 0)
            .disabled(showMismatchAlert)

            // Sample rate mismatch overlay
            if showMismatchAlert {
                Color.black.opacity(0.3)
                    .ignoresSafeArea()

                SampleRateMismatchAlert(
                    streamRate: UInt32(sampleRate),
                    deviceRate: driverManager.currentDeviceSampleRate,
                    onChangeDevice: {
                        handleChangeDeviceSampleRate()
                    },
                    onCancel: {
                        showMismatchAlert = false
                    }
                )
                .shadow(radius: 20)
                .transition(.scale.combined(with: .opacity))
            }
        }
        .animation(.easeInOut(duration: 0.2), value: showMismatchAlert)
    }

    // MARK: - Validation

    private var multicastIPError: String? {
        let trimmed = multicastIP.trimmingCharacters(in: .whitespaces)
        guard !trimmed.isEmpty else { return nil }
        let parts = trimmed.components(separatedBy: ".")
        guard parts.count == 4 else { return "Must be a valid IPv4 address (e.g. 239.0.0.1)" }
        for part in parts {
            guard let octet = Int(part), octet >= 0, octet <= 255 else {
                return "Each octet must be 0-255"
            }
        }
        guard let first = Int(parts[0]), first >= 224, first <= 239 else {
            return "Multicast range is 224.0.0.0 - 239.255.255.255"
        }
        return nil
    }

    private var portError: String? {
        let trimmed = port.trimmingCharacters(in: .whitespaces)
        guard !trimmed.isEmpty else { return nil }
        guard let portNum = Int(trimmed) else { return "Port must be a number" }
        guard portNum >= 1024, portNum <= 65535 else { return "Port must be 1024-65535" }
        return nil
    }

    private var isValid: Bool {
        !streamName.isEmpty && !multicastIP.isEmpty && !port.isEmpty && multicastIPError == nil && portError == nil
            && driverManager.totalChannelsUsed + numChannels <= 128
            && driverManager.activeCompatibilityProfile.direction != .transmitOnly
    }

    private var validationFailureReason: String? {
        if streamName.isEmpty { return "Stream name is required" }
        if multicastIP.isEmpty { return "Multicast IP is required" }
        if port.isEmpty { return "Port is required" }
        if let err = multicastIPError { return err }
        if let err = portError { return err }
        if driverManager.totalChannelsUsed + numChannels > 128 { return "Channel limit exceeded" }
        // This view only ever creates a receive stream — a transmit-only
        // profile (DAC3202) has no network input to receive from.
        if driverManager.activeCompatibilityProfile.direction == .transmitOnly {
            return "\(driverManager.activeCompatibilityProfile.name) is transmit-only"
        }
        return nil
    }

    private func handleChangeDeviceSampleRate() {
        if driverManager.changeSampleRate(to: UInt32(sampleRate), for: streamName) {
            showMismatchAlert = false
            addStream()
        }
    }

    private func addStream() {
        guard let portNum = UInt16(port) else { return }

        let result = driverManager.addStream(
            name: streamName,
            multicastIP: multicastIP,
            port: portNum,
            numChannels: UInt16(numChannels),
            sampleRate: UInt32(sampleRate),
            encoding: encoding,
            ttl: UInt8(ttl),
            ptpDomain: ptpDomain,
            description: streamDescription.isEmpty ? nil : streamDescription
        )

        switch result {
        case .success:
            dismiss()
        case .sampleRateMismatch:
            showMismatchAlert = true
        case .channelLimitExceeded:
            driverManager.explainRefusal(result, of: streamName)
        }
    }
}

// MARK: - Preview
