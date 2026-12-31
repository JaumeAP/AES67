//
// DriverManager+SampleRate.swift
// AES67 Manager
// The sample rate of the device: reading, setting and what locks it
//

import Foundation
import CoreAudio

extension DriverManager {
    // MARK: - Sample Rate Management

    /// Loads the current device sample rate from CoreAudio
    func loadDeviceSampleRate() {
        guard let deviceID = findAES67DeviceID() else {
            // Fall back to default if device not found
            currentDeviceSampleRate = 48000.0
            return
        }

        var propertyAddress = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyNominalSampleRate,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )

        var sampleRate: Float64 = 48000.0
        var dataSize = UInt32(MemoryLayout<Float64>.size)

        let status = AudioObjectGetPropertyData(
            deviceID,
            &propertyAddress,
            0,
            nil,
            &dataSize,
            &sampleRate
        )

        if status == noErr {
            currentDeviceSampleRate = sampleRate
        } else {
            print("Failed to get device sample rate: \(status)")
            currentDeviceSampleRate = 48000.0
        }
    }

    /// Sets the device sample rate
    /// - Parameter rate: The target sample rate in Hz
    /// - Returns: true if successful, false otherwise
    @discardableResult
    func setDeviceSampleRate(_ rate: Double) -> Bool {
        guard Self.supportedSampleRates.contains(rate) else {
            print("Unsupported sample rate: \(rate)")
            return false
        }

        guard let deviceID = findAES67DeviceID() else {
            print("AES67 device not found")
            return false
        }

        var propertyAddress = AudioObjectPropertyAddress(
            mSelector: kAudioDevicePropertyNominalSampleRate,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )

        // Check if property is settable
        var isSettable: DarwinBoolean = false
        let settableStatus = AudioObjectIsPropertySettable(deviceID, &propertyAddress, &isSettable)

        if settableStatus != noErr || !isSettable.boolValue {
            print("Sample rate property is not settable")
            return false
        }

        var sampleRate = Float64(rate)
        let dataSize = UInt32(MemoryLayout<Float64>.size)

        let status = AudioObjectSetPropertyData(
            deviceID,
            &propertyAddress,
            0,
            nil,
            dataSize,
            &sampleRate
        )

        if status == noErr {
            currentDeviceSampleRate = rate
            print("Device sample rate changed to \(Int(rate)) Hz")
            return true
        } else {
            print("Failed to set device sample rate: \(status)")
            return false
        }
    }

    // MARK: - Device sample rate selection
    //
    // Three states, because there are three genuinely different reasons the
    // rate might not be the user's to pick:
    //   - free: nothing constrains it
    //   - fixed by profile: the active profile permits exactly one rate
    //   - fixed by the stream: audio is already arriving, and the device
    //     must match what it receives
    // The third is why this is phrased as "follows what it receives" rather
    // than "locked": nothing is refusing the change, the answer is simply
    // already decided by the sender.

    enum SampleRateLock: Equatable {
        case free
        case byProfile(String)   // profile name
        case byStream(String)    // stream name
    }

    /// Rates this device could be set to under the active profile — the
    /// device's own list narrowed by what the profile accepts.
    var selectableSampleRates: [Double] {
        let allowed = Set(activeCompatibilityProfile.allowedSampleRates.map(Double.init))
        let rates = Self.supportedSampleRates.filter { allowed.contains($0) }
        // A profile listing rates this device doesn't offer would otherwise
        // leave nothing selectable at all; fall back to the device's own.
        return rates.isEmpty ? Self.supportedSampleRates : rates
    }

    /// Why the sample rate can't be changed right now, if it can't.
    var sampleRateLock: SampleRateLock {
        // A running stream wins: the device has to match what's arriving,
        // and changing it underneath would break the stream that's already
        // working.
        if let stream = streams.first(where: { $0.isActive }) {
            return .byStream(stream.name)
        }
        if selectableSampleRates.count == 1 {
            return .byProfile(activeCompatibilityProfile.name)
        }
        return .free
    }

    /// Returns a formatted string for the sample rate
    static func formatSampleRate(_ rate: Double) -> String {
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
