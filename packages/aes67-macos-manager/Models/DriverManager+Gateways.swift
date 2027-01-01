//
// DriverManager+Gateways.swift
// AES67 Manager
// The custom properties of the running driver: its PTP diagnostics and what it
// has found on the network
//

import CoreAudio
import Foundation

extension DriverManager {
    // MARK: - PTP Diagnostics Gateway
    //
    // Reads AES67Device's custom property — Shared/CustomProperties.h,
    // kPTPDiagnosticsPropertySelector — the live bridge from the running
    // driver process (inside coreaudiod) to this app. AudioObjectGetPropertyData
    // is already cross-process, so this needed no XPC or shared files: the
    // driver registers the property (RegisterCustomProperty in
    // Driver/AES67Device.cpp), any client queries it.
    //
    // Must match Shared/CustomProperties.h's kPTPDiagnosticsPropertySelector
    // exactly — there's no shared header across the C++/Swift boundary, so
    // this is kept in sync by hand.
    private static let kPTPDiagnosticsPropertySelector: AudioObjectPropertySelector = 0x6136_3764  // 'a67d'

    /// Live diagnostics from the running driver, or nil if the driver isn't
    /// loaded, doesn't expose this property (e.g. an older build without
    /// this gateway), or the query otherwise fails. Callers should fall
    /// back to something else — see PTPDiagnosticView.refreshDiagnostics().
    func fetchLivePTPDiagnostics() -> PTPDiagnostics? {
        guard let deviceID = findAES67DeviceID() else { return nil }

        var address = AudioObjectPropertyAddress(
            mSelector: Self.kPTPDiagnosticsPropertySelector,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        guard AudioObjectHasProperty(deviceID, &address) else { return nil }

        var dataSize: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(deviceID, &address, 0, nil, &dataSize) == noErr else {
            return nil
        }

        // Unmanaged, for the same reason as the CFString properties in
        // DriverManager+PTP.swift.
        var cfDict: Unmanaged<CFDictionary>? = nil
        guard AudioObjectGetPropertyData(deviceID, &address, 0, nil, &dataSize, &cfDict) == noErr,
            let dict = cfDict?.takeRetainedValue() as? [String: Any]
        else {
            return nil
        }

        var diag = PTPDiagnostics()
        diag.isConnected = dict["isConnected"] as? Bool ?? false
        diag.isLocked = dict["isLocked"] as? Bool ?? false
        diag.masterClockID = dict["masterClockID"] as? String
        diag.clockClass = (dict["clockClass"] as? Int64).map(Int.init) ?? 248
        diag.clockAccuracy = (dict["clockAccuracy"] as? Int64).map(Int.init) ?? 254
        diag.offsetNs = dict["offsetNs"] as? Int64 ?? 0
        diag.currentDomain = (dict["currentDomain"] as? Int64).map(Int.init) ?? 0
        diag.role = (dict["role"] as? String) == "master" ? .master : .slave
        diag.everWasMaster = dict["everWasMaster"] as? Bool ?? false
        diag.hasCompetitor = dict["hasCompetitor"] as? Bool ?? false
        diag.competitorPriority1 = (dict["competitorPriority1"] as? Int64).map(Int.init) ?? 0
        diag.competitorPriority2 = (dict["competitorPriority2"] as? Int64).map(Int.init) ?? 0
        diag.syncMessagesReceived = (dict["syncMessagesReceived"] as? Int64).map(Int.init) ?? 0
        diag.announceMessagesReceived = (dict["announceMessagesReceived"] as? Int64).map(Int.init) ?? 0
        // Not there while the driver has not measured it, nor from a driver that
        // does not say it: a zero would be shown as the best there is.
        diag.offsetStdDev = (dict["offsetDeviationNs"] as? Int64).map(Double.init)
        return diag
    }

    // MARK: - SAP Discovery Gateway
    //
    // Second custom property on the same gateway — Shared/CustomProperties.h,
    // kDiscoveredSessionsPropertySelector — carrying the sessions other
    // devices are announcing over SAP. Kept in sync by hand with that
    // header, same as the diagnostics selector.
    private static let kDiscoveredSessionsPropertySelector: AudioObjectPropertySelector = 0x6136_3773  // 'a67s'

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
    private static let kPtpPeersPropertySelector: AudioObjectPropertySelector = 0x6136_3765  // 'a67e'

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
    private static let kRtcpReceiversPropertySelector: AudioObjectPropertySelector = 0x6136_3772  // 'a67r'

    struct RtcpReceiver: Identifiable, Equatable {
        let ssrc: UInt32
        let sourceIp: String
        let cname: String
        let packetCount: Int
        var id: UInt32 { ssrc }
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
            let entries = cfArray?.takeRetainedValue() as? [[String: Any]]
        else {
            return []
        }

        return entries
    }

    func fetchDiscoveredSessions() -> [DiscoveredSession] {
        return fetchPropertyArray(Self.kDiscoveredSessionsPropertySelector).compactMap { entry in
            guard let name = entry["sessionName"] as? String,
                let source = entry["sourceAddress"] as? String
            else { return nil }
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
