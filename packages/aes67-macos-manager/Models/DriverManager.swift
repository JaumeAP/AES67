//
// DriverManager.swift
// AES67 Manager - Build #12
// Main interface for managing the AES67 driver
//

import Foundation
import SwiftUI
import CoreAudio

class DriverManager: ObservableObject {
    @Published var streams: [StreamInfo] = []

    /// Whether the driver bundle is in the HAL. Installed, not necessarily
    /// publishing anything — see isDeviceActive.
    @Published var isDriverInstalled: Bool = false

    /// Whether this app carries a later driver than the one installed.
    @Published var isDriverUpdateAvailable: Bool = false

    /// From the press of Install or Update until the last step of it is done.
    /// launchd takes a while to let go of the daemon that is replaced, and a
    /// second install in the middle of that would find it half gone.
    @Published private(set) var isInstalling: Bool = false

    /// Runs `steps` as the one install in progress; does nothing while another
    /// runs. isInstalling stays true until `steps` calls `done`, on the thread
    /// that calls it.
    func runInstall(_ steps: (_ done: @escaping () -> Void) -> Void) {
        guard !isInstalling else { return }
        isInstalling = true
        steps { self.isInstalling = false }
    }

    /// Whether the installed driver publishes its device to Core Audio.
    ///
    /// Two separate things: the bundle can sit in the HAL while the device it
    /// would publish is absent from every application's device list. That is
    /// what makes the startup-read settings editable — the driver reads them
    /// when Core Audio constructs the plug-in, so changing them while a device
    /// is live would leave the UI saying one thing and the driver doing
    /// another. Deactivate, edit, activate.
    ///
    /// True when nothing has been written yet, matching the driver's own
    /// default (Driver/DeviceActivation.h).
    @Published var isDeviceActive: Bool = true
    @Published var showAddStreamSheet: Bool = false
    @Published var totalChannelsUsed: Int = 0

    // Sample rate management
    @Published var currentDeviceSampleRate: Double = 48000.0

    // Supported sample rates for the device
    static let supportedSampleRates: [Double] = [44100, 48000, 88200, 96000, 176400, 192000]

    let configURL = FileManager.default.homeDirectoryForCurrentUser
        .appendingPathComponent("Library/Application Support/AES67Driver/config.json")

    private var refreshTimer: Timer?
    private var currentRefreshInterval: Double = 1.0

    /// True when the installation has asked to be findable every way. Absent
    /// file means false, which is what the profile alone deciding looks like.
    @Published var discoveryRunsEveryRoute: Bool = false

    @Published var ptpMasterCapable: Bool = false

    /// What the driver last applied, from ptp_applied.json; nil until the driver
    /// has written it. The screen shows these, because the driver applies a
    /// newly selected profile only when Core Audio next starts it.
    @Published var appliedPTPRole: String? = nil
    @Published var appliedMasterCapable: Bool? = nil

    /// The PTP role the screen shows: the one the driver applied, or the active
    /// profile's when the driver has not written its state yet.
    var shownPTPRole: PTPRoleConstraint {
        switch appliedPTPRole {
        case "ForcedMaster": return .forcedMaster
        case "ForcedSlave": return .forcedSlave
        case "Any": return .any
        default: return activeCompatibilityProfile.ptpRole
        }
    }

    /// Whether the selected profile's role differs from the one the driver
    /// applied: the change takes effect after a restart.
    var ptpRestartPending: Bool {
        appliedPTPRole != nil && shownPTPRole != activeCompatibilityProfile.ptpRole
    }

    /// Whether the driver is master capable: what it applied, when it has
    /// written that; otherwise the profile's fixed role, or the saved setting.
    var effectiveMasterCapable: Bool {
        if let appliedMasterCapable { return appliedMasterCapable }
        switch activeCompatibilityProfile.ptpRole {
        case .forcedMaster: return true
        case .forcedSlave: return false
        case .any: return ptpMasterCapable
        }
    }
    /// Whether the driver runs a PTP clock at all. On by default, as in
    /// PTPMasterSettings, which says why.
    @Published var ptpEnabled: Bool = true
    /// Whether to refuse audio until the clock locks. Only meaningful with
    /// ptpEnabled; off by default because on a system carrying audio
    /// today it can only take audio away.
    @Published var ptpRequireLock: Bool = false

    // The announced dataset, read and written so an installation's values
    // survive a save from this app. No controls for them yet.
    @Published var ptpPriority1: Int = 128
    @Published var ptpPriority2: Int = 128
    @Published var ptpClockClass: Int = 248
    @Published var ptpClockAccuracy: Int = 0xFE
    @Published var ptpSyncIntervalMs: Int = 125
    @Published var ptpAnnounceIntervalMs: Int = 1000
    @Published var ptpDelayReqIntervalMs: Int = 1000
    @Published var ptpDelayMechanism: String = "e2e"
    @Published var ptpDscp: Int = -1
    @Published var ptpClockSourceKind: String = "internal" // "internal" | "localAudioDevice"
    @Published var ptpLockToDeviceUID: String = ""

    // Two independent selections — input (RX, network -> Core Audio) and
    // output (TX, Core Audio -> network) — because direction isn't symmetric
    // once a compatibility profile restricts it: CP850 is receive-only from
    // this driver's own point of view, DAC3202 is transmit-only. ContentView
    // disables whichever selector the active profile rules out, alongside
    // the existing "disabled while installed" lock. Mirrors
    // NetworkEngine/DeviceChannelSettings.h's rx/tx split.
    @Published var rxChannelCount: Int = 128
    @Published var rxAuxChannelEnabled: Bool = false
    @Published var txChannelCount: Int = 128
    @Published var txAuxChannelEnabled: Bool = false

    @Published var compatibilityProfileID: String = "aes67"

    @Published var amplifierUnit: Int = 1
    /// Channel count of each unit in the chain (unit 1 first). Units need not
    /// be the same size — a 16/24/32 mix each takes 2/3/4 flows — so this
    /// drives the source-port offset for the selected unit. An empty entry or
    /// 0 falls back to this driver's own output width. Mirror of
    /// AmplifierUnitSettings::chainUnitChannels; persisted in amplifier_unit.json.
    @Published var chainUnitChannels: [Int] = []

    /// Safety cushion in samples before a receiver starts handing audio to
    /// Core Audio. 0 = the receiver's own default. Higher survives worse
    /// network jitter and costs exactly that much latency. Stored in the
    /// same file as the amplifier unit.
    @Published var playoutDelaySamples: Int = 0

    @Published var discoveredSessions: [DiscoveredSession] = []

    @Published var ptpPeers: [DiscoveredPeer] = []

    @Published var rtcpReceivers: [RtcpReceiver] = []

    // Per-element model assignment (stage 2b). PTP gives vendor + role but not
    // model, so the user confirms each detected element's model; that maps to
    // a channel count via DolbyModelCatalog. Keyed by the peer's clock id so
    // the choice sticks to that physical unit across refreshes. Persisted in
    // UserDefaults — a ManagerApp-side preference, not a driver setting.
    @Published var peerModelAssignments: [String: String] = [:] // clockId -> modelId
    let peerAssignmentsKey = "peerModelAssignments"

    init() {
        currentRefreshInterval = UserDefaults.standard.double(forKey: "refreshInterval")
        if currentRefreshInterval < 0.5 { currentRefreshInterval = 1.0 }
        checkDriverStatus()
        loadDeviceActivation()
        loadConfiguration()
        loadDeviceSampleRate()
        loadPTPMasterSettings()
        loadDeviceChannelSettings()
        loadCompatibilityProfile()
        loadAmplifierUnit()
        loadPeerAssignments()
        startAutoRefresh()
    }

    /// Writes a settings dictionary as pretty-printed JSON to `path` with
    /// administrator privileges, the way the device-active flag and
    /// discovery routing already do: staged unprivileged to a temporary file
    /// and copied into place by a privileged script, never echoed from
    /// inside it (a shell command is an AppleScript string literal, and JSON
    /// is double quotes and newlines — putting it there ends the literal).
    ///
    /// Used for settings the driver reads from inside coreaudiod, whose HOME
    /// is not the logged-in user's, so an unprivileged copy under ~/Library
    /// would never be seen.
    /// `driverWritesDirectory`: the driver (_coreaudiod) also writes files beside
    /// this one, so the directory is handed to it. Set only where it does.
    func writeConfigWithPrivileges(_ obj: [String: Any], to path: String,
                                   failureTitle: String, failureVerb: String,
                                   driverWritesDirectory: Bool = false) {
        let staged = URL(fileURLWithPath: NSTemporaryDirectory())
            .appendingPathComponent("aes67-config-\(UUID().uuidString).json")
        do {
            let data = try JSONSerialization.data(withJSONObject: obj, options: [.prettyPrinted])
            try data.write(to: staged, options: .atomic)
        } catch {
            showAlert(title: failureTitle,
                     message: "Could not \(failureVerb): \(error.localizedDescription)")
            return
        }
        defer { try? FileManager.default.removeItem(at: staged) }

        let directory = (path as NSString).deletingLastPathComponent
        let q = PrivilegedScript.shellQuoted
        var commands = [
            "mkdir -p \(q(directory))",
            "/bin/cp \(q(staged.path)) \(q(path))",
            "chown root:wheel \(q(path))",
            "chmod 644 \(q(path))",
        ]
        if driverWritesDirectory {
            commands.append("chown _coreaudiod \(q(directory))")
        }
        guard let source = PrivilegedScript.adminShell(commands) else {
            showAlert(title: failureTitle,
                     message: "The command could not be built. This is a defect, not something "
                            + "to retry.")
            return
        }
        let script = NSAppleScript(source: source)
        var error: NSDictionary?
        script?.executeAndReturnError(&error)

        if let error = error {
            showAlert(title: failureTitle,
                     message: "Could not \(failureVerb): \(error[NSAppleScript.errorMessage] ?? "Unknown error")")
        }
    }

    func refreshStatus() {
        checkDriverStatus()
        // In a real implementation, this would query the driver for current status
        // For now, we just refresh the driver status
    }

    // MARK: - Helpers

    private func startAutoRefresh() {
        refreshTimer?.invalidate()
        refreshTimer = Timer.scheduledTimer(withTimeInterval: currentRefreshInterval, repeats: true) { [weak self] _ in
            self?.refreshStatus()
        }
    }

    /// Updates the auto-refresh interval (called when user changes setting)
    func updateRefreshInterval(_ interval: Double) {
        guard interval >= 0.5, interval != currentRefreshInterval else { return }
        currentRefreshInterval = interval
        startAutoRefresh()
    }

    /// `openLoginItems` adds a button that opens the Login Items pane, for the
    /// one case where the message is asking the user to go there.
    /// Not private: the discovery window refuses a session whose description
    /// names a port that is not one, and says so the same way everything else
    /// here does.
    func showAlert(title: String, message: String, openLoginItems: Bool = false) {
        DispatchQueue.main.async {
            let alert = NSAlert()
            alert.messageText = title
            alert.informativeText = message
            alert.alertStyle = .informational
            if openLoginItems {
                alert.addButton(withTitle: "Open Login Items")
                alert.addButton(withTitle: "Later")
                if alert.runModal() == .alertFirstButtonReturn,
                   let url = URL(string: "x-apple.systempreferences:com.apple.LoginItems-Settings.extension") {
                    NSWorkspace.shared.open(url)
                }
            } else {
                alert.runModal()
            }
        }
    }

    /// Finds the AES67 virtual audio device ID
    func findAES67DeviceID() -> AudioDeviceID? {
        var propertyAddress = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )

        var dataSize: UInt32 = 0
        var status = AudioObjectGetPropertyDataSize(
            AudioObjectID(kAudioObjectSystemObject),
            &propertyAddress,
            0,
            nil,
            &dataSize
        )

        guard status == noErr else { return nil }

        let deviceCount = Int(dataSize) / MemoryLayout<AudioDeviceID>.size
        var devices = [AudioDeviceID](repeating: 0, count: deviceCount)

        status = AudioObjectGetPropertyData(
            AudioObjectID(kAudioObjectSystemObject),
            &propertyAddress,
            0,
            nil,
            &dataSize,
            &devices
        )

        guard status == noErr else { return nil }

        // Find AES67 device by name
        for device in devices {
            var namePropertyAddress = AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyDeviceName,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )

            var nameSize: UInt32 = 0
            status = AudioObjectGetPropertyDataSize(device, &namePropertyAddress, 0, nil, &nameSize)
            guard status == noErr else { continue }

            var name = [CChar](repeating: 0, count: Int(nameSize))
            status = AudioObjectGetPropertyData(device, &namePropertyAddress, 0, nil, &nameSize, &name)
            guard status == noErr else { continue }

            let deviceName = String(cString: name)
            if deviceName.contains("AES67") {
                return device
            }
        }

        return nil
    }

    deinit {
        refreshTimer?.invalidate()
    }
}
