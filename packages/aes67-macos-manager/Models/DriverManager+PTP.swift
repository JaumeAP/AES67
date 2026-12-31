//
// DriverManager+PTP.swift
// AES67 Manager
// PTP master clock settings and the diagnostics of the running driver
//

import Foundation
import CoreAudio

extension DriverManager {
    // MARK: - PTP Master Clock Source
    //
    // This is the one piece of PTP master configuration that's real, not
    // mock: it reads/writes the same ptp_master.json file
    // PTPMasterSettingsManager reads in the driver (NetworkEngine/PTP/
    // PTPMasterSettings.h) — same directory convention as streams.json
    // (configURL above), different filename. Takes effect on the driver's
    // next start (PTPClock's constructor loads it once, at construction),
    // not live — there's no running-driver IPC channel for that yet (see
    // ptpDiagnostics below, which is still mock for exactly that reason).

    struct PTPClockSourceOption: Identifiable, Equatable {
        let id: String       // "internal", or the device's UID
        let name: String
        let isInternal: Bool
        /// True for Avid HD hardware (Pro Tools HDX / HD Native).
        ///
        /// Nothing here talks DigiLink or reads the card's clock directly —
        /// that protocol is proprietary and its handshake is gated on an ID
        /// chip in genuine Avid interfaces. What makes this work is that
        /// Avid's own AudioServer publishes HDX/HD Native to CoreAudio as
        /// an ordinary device with its own hardware clock domain, so the
        /// existing "lock to a local audio device" path already reaches it.
        /// All this flag adds is recognising which device that is, so it
        /// can be offered by name and recommended, rather than sitting in
        /// the list as one more opaque entry.
        var isAvidHD: Bool = false
    }

    /// Whether Avid HD hardware is present as a clock source right now.
    ///
    /// "Right now" is load-bearing: Pro Tools takes the HDX/HD Native
    /// hardware exclusively and does not go through CoreAudio, so the
    /// device disappears from the system entirely the moment Pro Tools
    /// launches, and comes back when it quits. This can be true and false
    /// minutes apart on the same machine, without anything being wrong.
    var hasAvidHDClockSource: Bool {
        listAvailableClockSources().contains { $0.isAvidHD }
    }

    /// True when a specific device was chosen as the clock source and that
    /// device isn't currently present — Pro Tools having claimed it being
    /// the usual reason. The driver degrades honestly on its own
    /// (CoreAudioClockSource reports clockClass 248 and Unknown accuracy
    /// while the device is missing, so BMCA lets a better clock win); this
    /// is so the UI can say what happened rather than leaving the user to
    /// wonder why the clock quality dropped.
    var selectedClockSourceMissing: Bool {
        guard ptpClockSourceKind == "localAudioDevice", !ptpLockToDeviceUID.isEmpty else {
            return false
        }
        return !listAvailableClockSources().contains { $0.id == ptpLockToDeviceUID }
    }

    // Same file convention and same privileged path as the device-active flag
    // and discovery routing above, and for the same reason: the driver reads
    // this from inside coreaudiod, whose HOME is not the logged-in user's, so
    // a copy under ~/Library would never be seen.
    private static let ptpMasterConfigPath =
        "/Library/Application Support/AES67Driver/ptp_master.json"

    /// "Internal" plus every CoreAudio device that exposes its own clock
    /// domain (kAudioDevicePropertyClockDomain != 0) — same criterion as
    /// AudioClockDeviceList::listClockCapableAudioDevices() on the driver
    /// side, reimplemented here because this is a separate process with no
    /// way to call into the driver's C++ directly. Excludes the AES67
    /// device itself: it has no hardware clock of its own to offer back.
    func listAvailableClockSources() -> [PTPClockSourceOption] {
        var options: [PTPClockSourceOption] = [
            PTPClockSourceOption(id: "internal", name: "Internal (this Mac's clock)", isInternal: true)
        ]

        let aes67Device = findAES67DeviceID()

        var propertyAddress = AudioObjectPropertyAddress(
            mSelector: kAudioHardwarePropertyDevices,
            mScope: kAudioObjectPropertyScopeGlobal,
            mElement: kAudioObjectPropertyElementMain
        )
        var dataSize: UInt32 = 0
        guard AudioObjectGetPropertyDataSize(AudioObjectID(kAudioObjectSystemObject),
                                              &propertyAddress, 0, nil, &dataSize) == noErr else {
            return options
        }
        let deviceCount = Int(dataSize) / MemoryLayout<AudioDeviceID>.size
        var devices = [AudioDeviceID](repeating: 0, count: deviceCount)
        guard AudioObjectGetPropertyData(AudioObjectID(kAudioObjectSystemObject),
                                          &propertyAddress, 0, nil, &dataSize, &devices) == noErr else {
            return options
        }

        for device in devices {
            if let aes67 = aes67Device, device == aes67 { continue }

            var clockDomain: UInt32 = 0
            var clockAddr = AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyClockDomain,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )
            var size = UInt32(MemoryLayout<UInt32>.size)
            let status = AudioObjectGetPropertyData(device, &clockAddr, 0, nil, &size, &clockDomain)
            guard status == noErr, clockDomain != 0 else { continue }

            var uidAddr = AudioObjectPropertyAddress(
                mSelector: kAudioDevicePropertyDeviceUID,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )
            // Unmanaged<CFString>, not CFString?: taking a pointer to a
            // variable holding a CF object hands CoreAudio a slot it writes a
            // +1 reference into, and Swift's ARC does not know that. The
            // compiler says so ("forming UnsafeMutableRawPointer to a variable
            // of type Optional<CFString>"); this is what it is asking for.
            var uidRef: Unmanaged<CFString>? = nil
            var uidSize = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
            guard AudioObjectGetPropertyData(device, &uidAddr, 0, nil, &uidSize, &uidRef) == noErr,
                  let uid = uidRef?.takeRetainedValue() as String? else { continue }

            var nameAddr = AudioObjectPropertyAddress(
                mSelector: kAudioObjectPropertyName,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )
            var nameRef: Unmanaged<CFString>? = nil
            var nameSize = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
            let name: String
            if AudioObjectGetPropertyData(device, &nameAddr, 0, nil, &nameSize, &nameRef) == noErr,
               let n = nameRef?.takeRetainedValue() as String? {
                name = n
            } else {
                name = "(unnamed device)"
            }

            // Manufacturer rather than name: a user can rename a device in
            // Audio MIDI Setup, and "HDX" appearing in some other vendor's
            // product name shouldn't be enough to claim it's Avid hardware.
            var manufacturerAddr = AudioObjectPropertyAddress(
                mSelector: kAudioObjectPropertyManufacturer,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )
            var manufacturerRef: Unmanaged<CFString>? = nil
            var manufacturerSize = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
            var manufacturer = ""
            if AudioObjectGetPropertyData(device, &manufacturerAddr, 0, nil,
                                          &manufacturerSize, &manufacturerRef) == noErr,
               let m = manufacturerRef?.takeRetainedValue() as String? {
                manufacturer = m
            }
            let isAvidHD = manufacturer.localizedCaseInsensitiveContains("avid")
                || manufacturer.localizedCaseInsensitiveContains("digidesign")

            options.append(PTPClockSourceOption(
                id: uid,
                name: isAvidHD ? "\(name) — Pro Tools hardware (gone while Pro Tools runs)" : name,
                isInternal: false,
                isAvidHD: isAvidHD
            ))
        }

        // Plain alphabetical after Internal. An earlier version promoted
        // Avid HD to the top as the recommended choice; that was wrong —
        // Pro Tools takes the hardware exclusively and the device vanishes
        // while it runs, so it is the one option that can't be relied on
        // in the room it was meant for.
        return [options[0]] + options.dropFirst().sorted {
            $0.name.localizedStandardCompare($1.name) == .orderedAscending
        }
    }

    /// Loads the persisted choice, defaulting to master capability off
    /// (exactly the driver's original slave-only behavior) if the file
    /// doesn't exist yet.
    func loadPTPMasterSettings() {
        guard let data = FileManager.default.contents(atPath: Self.ptpMasterConfigPath),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any] else {
            ptpMasterCapable = false
            ptpClockSourceKind = "internal"
            ptpLockToDeviceUID = ""
            return
        }
        ptpMasterCapable = obj["masterCapable"] as? Bool ?? false
        ptpClockSourceKind = obj["clockSourceKind"] as? String ?? "internal"
        ptpEnabled = obj["ptpEnabled"] as? Bool ?? false
        ptpRequireLock = obj["requireLock"] as? Bool ?? false
        ptpLockToDeviceUID = obj["lockToDeviceUID"] as? String ?? ""

        // The announced dataset. The app does not offer controls for these
        // yet, but it MUST read them and write them back: this file is
        // rewritten whole on every save, and a field this side does not
        // know about is a field an installation loses the moment somebody
        // touches the clock source picker. Defaults mirror
        // PTPMasterSettings.
        ptpPriority1 = obj["priority1"] as? Int ?? 128
        ptpPriority2 = obj["priority2"] as? Int ?? 128
        ptpClockClass = obj["clockClass"] as? Int ?? 248
        ptpClockAccuracy = obj["clockAccuracy"] as? Int ?? 0xFE
        ptpSyncIntervalMs = obj["syncIntervalMs"] as? Int ?? 125
        ptpAnnounceIntervalMs = obj["announceIntervalMs"] as? Int ?? 1000
        ptpDelayReqIntervalMs = obj["delayReqIntervalMs"] as? Int ?? 1000
        ptpDelayMechanism = obj["delayMechanism"] as? String ?? "e2e"
        ptpDscp = obj["dscp"] as? Int ?? -1
    }

    /// Persists the current selection. The driver only reads this at
    /// startup (PTPClock's constructor) — changing it here doesn't affect
    /// an already-running driver; restart Core Audio (the existing
    /// "Restart Core Audio" action) to apply it.
    ///
    /// Written with administrator privileges, like the device-active flag:
    /// coreaudiod cannot see a copy under this user's home.
    func savePTPMasterSettings() {
        let obj: [String: Any] = [
            "version": "1.0",
            "masterCapable": ptpMasterCapable,
            "clockSourceKind": ptpClockSourceKind,
            "ptpEnabled": ptpEnabled,
            "requireLock": ptpRequireLock,
            "lockToDeviceUID": ptpLockToDeviceUID,
            "priority1": ptpPriority1,
            "priority2": ptpPriority2,
            "clockClass": ptpClockClass,
            "clockAccuracy": ptpClockAccuracy,
            "syncIntervalMs": ptpSyncIntervalMs,
            "announceIntervalMs": ptpAnnounceIntervalMs,
            "delayReqIntervalMs": ptpDelayReqIntervalMs,
            "delayMechanism": ptpDelayMechanism,
            "dscp": ptpDscp,
        ]
        writeConfigWithPrivileges(obj, to: Self.ptpMasterConfigPath,
                                  failureTitle: "Save Failed",
                                  failureVerb: "save the PTP clock source setting")
    }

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
    private static let kPTPDiagnosticsPropertySelector: AudioObjectPropertySelector = 0x61363764 // 'a67d'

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

        // Unmanaged, for the same reason as the CFString properties above.
        var cfDict: Unmanaged<CFDictionary>? = nil
        guard AudioObjectGetPropertyData(deviceID, &address, 0, nil, &dataSize, &cfDict) == noErr,
              let dict = cfDict?.takeRetainedValue() as? [String: Any] else {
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
}
