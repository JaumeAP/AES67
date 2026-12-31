//
// DriverManager+DetectedLayout.swift
// AES67 Manager
// Models assigned to the detected elements and the channel layout they imply
//

import Foundation

extension DriverManager {
    /// PTP peers that are sources to us (masters we would follow) — the
    /// Input side of the found-elements list.
    var inputPeers: [DiscoveredPeer] { ptpPeers.filter { $0.isInput } }

    /// PTP peers that are sinks we feed (slaves following us) — the Output
    /// side, and where the DMA unit count is read off.
    var outputPeers: [DiscoveredPeer] { ptpPeers.filter { $0.isOutput } }

    func loadPeerAssignments() {
        if let dict = UserDefaults.standard.dictionary(forKey: peerAssignmentsKey) as? [String: String] {
            peerModelAssignments = dict
        }
    }

    /// Assign (or clear, with nil) a detected element's model and persist it.
    func assignPeerModel(_ clockId: String, _ modelId: String?) {
        if let modelId = modelId {
            peerModelAssignments[clockId] = modelId
        } else {
            peerModelAssignments.removeValue(forKey: clockId)
        }
        UserDefaults.standard.set(peerModelAssignments, forKey: peerAssignmentsKey)
    }

    /// The model id assigned to a peer, if any.
    func assignedModelId(_ clockId: String) -> String? { peerModelAssignments[clockId] }

    /// Total input channels the found+assigned input elements would contribute
    /// — what stage 2c will turn into the driver's input channel count.
    var resolvedInputChannels: Int {
        DolbyModelCatalog.totalChannels(inputPeers.compactMap { peerModelAssignments[$0.clockId] }, .input)
    }

    /// Total output channels the found+assigned output elements would contribute.
    var resolvedOutputChannels: Int {
        DolbyModelCatalog.totalChannels(outputPeers.compactMap { peerModelAssignments[$0.clockId] }, .output)
    }

    // Stage 2c: turn the resolved totals into the driver's usable channel
    // counts. The driver accepts any group of 8 up to 128 (see
    // DeviceChannelSettings::allowedChannelCounts), so a resolved total that is
    // itself a multiple of 8 — which every catalog sum is (16/24/32 units) —
    // is exposed exactly. ceilToAllowedChannelCount only rounds up when a
    // total somehow isn't group-aligned, to the next group of 8.
    static func ceilToAllowedChannelCount(_ n: Int) -> Int {
        for count in allowedChannelCounts where count >= n { return count }
        return maxDeviceChannels
    }

    /// The input channel count the detected+assigned input elements imply,
    /// rounded up to a supported size (0 stays 0 — nothing assigned).
    var suggestedInputChannelCount: Int {
        resolvedInputChannels == 0 ? 0 : Self.ceilToAllowedChannelCount(resolvedInputChannels)
    }

    /// Same for output.
    var suggestedOutputChannelCount: Int {
        resolvedOutputChannels == 0 ? 0 : Self.ceilToAllowedChannelCount(resolvedOutputChannels)
    }

    /// Apply the suggested count for one side to the device channel selection
    /// and persist it. Takes effect on the next driver start, exactly like the
    /// manual selector — the device reads device_channels.json when Core Audio
    /// constructs it. No-op if nothing is assigned on that side.
    func applyDetectedLayout(_ direction: DolbyIoDirection) {
        switch direction {
        case .input:
            let count = suggestedInputChannelCount
            guard count > 0 else { return }
            rxChannelCount = count
        case .output:
            let count = suggestedOutputChannelCount
            guard count > 0 else { return }
            txChannelCount = count
        }
        saveDeviceChannelSettings()
    }
}
