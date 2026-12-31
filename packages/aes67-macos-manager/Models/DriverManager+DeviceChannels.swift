//
// DriverManager+DeviceChannels.swift
// AES67 Manager
// How many of the device's channels are used, on input and on output
//

import Foundation

extension DriverManager {
    // MARK: - Device Channel Count
    //
    // Mirrors NetworkEngine/DeviceChannelSettings.h, same file both
    // processes read/write (device_channels.json, alongside ptp_master.json).
    //
    // This does NOT change what the device advertises: Core Audio always
    // sees all 128 channels. It caps how many of them StreamChannelMapper
    // will assign to streams — declare them all, use the selected subset.
    // The driver reads it once when Core Audio constructs the device, so a
    // change only takes effect on the next start, which is why the UI
    // disables the selector while the driver is installed.

    /// Selectable totals. Matches DeviceChannelSettings::allowedChannelCounts()
    /// — every group of 8 up to 128 (a usable-channel cap on the fixed
    /// 128-channel buffers), so a detected layout lands exactly instead of
    /// rounding to a coarse preset.
    static let allowedChannelCounts: [Int] = Array(stride(from: 8, through: 128, by: 8))

    /// Everything is a multiple of this; the aux pair gets a whole group.
    static let channelGroupSize = 8
    /// Fixed capacity of the driver's RT ring buffers — the hard ceiling.
    static let maxDeviceChannels = 128

    // Same file convention and same privileged path as the device-active
    // flag in DriverManager+ActivationAndDiscovery.swift, and for the same
    // reason: the driver reads this from inside
    // coreaudiod, whose HOME is not the logged-in user's, so a copy under
    // ~/Library would never be seen.
    private static let deviceChannelsConfigPath =
        "/Library/Application Support/AES67Driver/device_channels.json"

    /// Channels the device will actually expose on input: the RX selection
    /// plus its auxiliary group when enabled. Mirrors
    /// DeviceChannelSelection::totalChannelCount().
    var totalRxChannelCount: Int {
        let total = rxChannelCount + (rxAuxChannelEnabled ? Self.channelGroupSize : 0)
        return min(total, Self.maxDeviceChannels)
    }

    /// Same as totalRxChannelCount, for output.
    var totalTxChannelCount: Int {
        let total = txChannelCount + (txAuxChannelEnabled ? Self.channelGroupSize : 0)
        return min(total, Self.maxDeviceChannels)
    }

    /// The auxiliary group can't fit on top of 128 — the RT buffers are
    /// fixed at that size. The UI uses this to disable the checkbox rather
    /// than let the driver silently drop the request.
    var rxAuxChannelFitsAtCurrentCount: Bool {
        rxChannelCount + Self.channelGroupSize <= Self.maxDeviceChannels
    }

    /// Same as rxAuxChannelFitsAtCurrentCount, for output.
    var txAuxChannelFitsAtCurrentCount: Bool {
        txChannelCount + Self.channelGroupSize <= Self.maxDeviceChannels
    }

    func loadDeviceChannelSettings() {
        guard let data = FileManager.default.contents(atPath: Self.deviceChannelsConfigPath),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            rxChannelCount = 128
            rxAuxChannelEnabled = false
            txChannelCount = 128
            txAuxChannelEnabled = false
            return
        }
        let rxCount = obj["rxChannelCount"] as? Int ?? 128
        rxChannelCount = Self.allowedChannelCounts.contains(rxCount) ? rxCount : 128
        rxAuxChannelEnabled = (obj["rxAuxChannelEnabled"] as? Bool ?? false) && rxAuxChannelFitsAtCurrentCount

        let txCount = obj["txChannelCount"] as? Int ?? 128
        txChannelCount = Self.allowedChannelCounts.contains(txCount) ? txCount : 128
        txAuxChannelEnabled = (obj["txAuxChannelEnabled"] as? Bool ?? false) && txAuxChannelFitsAtCurrentCount
    }

    func saveDeviceChannelSettings() {
        // Keep the fields consistent before writing: the driver's
        // DeviceChannelSelection::isValid() rejects aux-at-128 outright, and
        // a rejected file silently falls back to defaults — worse than
        // correcting it here.
        if !rxAuxChannelFitsAtCurrentCount { rxAuxChannelEnabled = false }
        if !txAuxChannelFitsAtCurrentCount { txAuxChannelEnabled = false }

        let obj: [String: Any] = [
            "version": "1.0",
            "rxChannelCount": rxChannelCount,
            "rxAuxChannelEnabled": rxAuxChannelEnabled,
            "txChannelCount": txChannelCount,
            "txAuxChannelEnabled": txAuxChannelEnabled,
        ]
        writeConfigWithPrivileges(obj, to: Self.deviceChannelsConfigPath,
                                  failureTitle: "Save Failed",
                                  failureVerb: "save the channel count setting")
    }
}
