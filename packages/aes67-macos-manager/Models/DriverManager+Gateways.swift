//
// DriverManager+Gateways.swift
// AES67 Manager
// What the running driver has found on the network, and what follows from it
//

import Foundation
import CoreAudio

extension DriverManager {
    // MARK: - SAP Discovery Gateway
    //
    // Second custom property on the same gateway — Shared/CustomProperties.h,
    // kDiscoveredSessionsPropertySelector — carrying the sessions other
    // devices are announcing over SAP. Kept in sync by hand with that
    // header, same as the diagnostics selector above.
    private static let kDiscoveredSessionsPropertySelector: AudioObjectPropertySelector = 0x61363773 // 'a67s'

    /// One AES67 session another device is announcing on the network.
    // The session types themselves are plain values and live in
    // Models/SessionList.swift, where run-tests.sh can reach them without
    // Core Audio. These names are what the rest of the app already calls
    // them.
    typealias DiscoveryRoute = SessionDiscoveryRoute
    typealias DiscoveredSession = DiscoveredNetworkSession

    // Third custom property on the same gateway — Shared/CustomProperties.h,
    // kPtpPeersPropertySelector ('a67e') — the passive-PTP peer list, used to
    // show which Dolby elements are on the network. Kept in sync by hand with
    // that header, same as the selectors above.
    private static let kPtpPeersPropertySelector: AudioObjectPropertySelector = 0x61363765 // 'a67e'

    /// A distinct PTP participant seen on the network. A "master" peer is a
    /// source we would follow (an input, e.g. CP850/CP950); a "slave" peer is
    /// a sink we feed (an output, e.g. DAC3202/DMA); distinct slaves are the
    /// count of chained DMA units. The vendor OUI is the first three bytes of
    /// the clock identity — how a Dolby element is recognised.
    struct DiscoveredPeer: Identifiable, Equatable {
        enum Role: String { case master, slave, mixed, unknown }
        let clockId: String
        let oui: String
        let role: Role
        let sourceIp: String
        let domain: Int
        let messageCount: Int

        var id: String { clockId }

        /// From our side: a master peer feeds us (input), a slave peer is fed
        /// by us (output). Mixed/unknown map to neither.
        var isInput: Bool { role == .master }
        var isOutput: Bool { role == .slave }
    }

    // Fourth custom property — kRtcpReceiversPropertySelector ('a67r'): the
    // receivers that have sent RTCP reports on this driver's transmit streams,
    // the second amplifier-detection vector beside PTP.
    private static let kRtcpReceiversPropertySelector: AudioObjectPropertySelector = 0x61363772 // 'a67r'

    struct RtcpReceiver: Identifiable, Equatable {
        let ssrc: UInt32
        let sourceIp: String
        let cname: String
        let packetCount: Int
        var id: UInt32 { ssrc }
    }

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

    /// The array a custom AudioObject property publishes, as dictionaries.
    ///
    /// Empty when the driver is not loaded, is an older build without the
    /// property, or simply has nothing to report — none of which are errors
    /// worth telling apart here, and all of which the caller shows the same
    /// way. Written once because the three readers below were the same eleven
    /// lines with one selector changed.
    private func fetchPropertyArray(
        _ selector: AudioObjectPropertySelector
    ) -> [[String: Any]] {
        guard let deviceID = findAES67DeviceID() else { return [] }

        var address = AudioObjectPropertyAddress(
            mSelector: selector,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        guard AudioObjectHasProperty(deviceID, &address) else { return [] }

        var dataSize: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(deviceID, &address, 0, nil, &dataSize) == noErr else {
            return []
        }

        var cfArray: Unmanaged<CFArray>? = nil
        guard AudioObjectGetPropertyData(deviceID, &address, 0, nil, &dataSize, &cfArray) == noErr,
              let entries = cfArray?.takeRetainedValue() as? [[String: Any]] else {
            return []
        }

        return entries
    }

    func fetchDiscoveredSessions() -> [DiscoveredSession] {
        return fetchPropertyArray(Self.kDiscoveredSessionsPropertySelector).compactMap { entry in
            guard let name = entry["sessionName"] as? String,
                  let source = entry["sourceAddress"] as? String else { return nil }
            // Older drivers publish no "sources" key at all; everything they
            // list came from SAP, so that is what an absent key means.
            let routes = (entry["sources"] as? [String] ?? ["sap"])
                .compactMap { DiscoveryRoute(rawValue: $0) }
            return DiscoveredSession(
                sessionName: name,
                sourceAddress: source,
                multicastAddress: entry["multicastAddress"] as? String ?? "",
                port: (entry["port"] as? Int64).map(Int.init) ?? 5004,
                ptpDomain: (entry["ptpDomain"] as? Int64).map(Int.init) ?? 0,
                sdp: entry["sdp"] as? String ?? "",
                routes: routes.isEmpty ? [.sap] : routes
            )
        }
    }

    /// Refreshes discoveredSessions on the main thread. Called by the
    /// discovery UI while it's open rather than on the shared auto-refresh
    /// timer — there's no reason to keep querying when nobody's looking.
    func refreshDiscoveredSessions() {
        let sessions = fetchDiscoveredSessions()
        DispatchQueue.main.async {
            self.discoveredSessions = sessions
        }
    }

    /// PTP peers currently seen, straight from the running driver. Empty when
    /// the driver isn't loaded, is an older build without this property, or
    /// simply hasn't heard any PTP traffic yet — none of which are errors.
    func fetchPtpPeers() -> [DiscoveredPeer] {
        return fetchPropertyArray(Self.kPtpPeersPropertySelector).compactMap { entry in
            guard let clockId = entry["clockId"] as? String else { return nil }
            let roleStr = entry["role"] as? String ?? "unknown"
            return DiscoveredPeer(
                clockId: clockId,
                oui: entry["oui"] as? String ?? "",
                role: DiscoveredPeer.Role(rawValue: roleStr) ?? .unknown,
                sourceIp: entry["sourceIp"] as? String ?? "",
                domain: (entry["domain"] as? Int64).map(Int.init) ?? 0,
                messageCount: (entry["messageCount"] as? Int64).map(Int.init) ?? 0
            )
        }
    }

    /// Refreshes ptpPeers on the main thread. Called by the UI showing the
    /// found-elements list while it's open.
    func refreshPtpPeers() {
        let peers = fetchPtpPeers()
        DispatchQueue.main.async {
            self.ptpPeers = peers
        }
    }

    func fetchRtcpReceivers() -> [RtcpReceiver] {
        return fetchPropertyArray(Self.kRtcpReceiversPropertySelector).compactMap { entry in
            guard let ssrc = entry["ssrc"] as? Int64 else { return nil }
            return RtcpReceiver(
                ssrc: UInt32(truncatingIfNeeded: ssrc),
                sourceIp: entry["sourceIp"] as? String ?? "",
                cname: entry["cname"] as? String ?? "",
                packetCount: (entry["packetCount"] as? Int64).map(Int.init) ?? 0
            )
        }
    }

    func refreshRtcpReceivers() {
        let recv = fetchRtcpReceivers()
        DispatchQueue.main.async {
            self.rtcpReceivers = recv
        }
    }
}
