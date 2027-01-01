//
// DriverManager+PTP.swift
// AES67 Manager
// PTP master clock settings and the clock sources to choose from
//

import CoreAudio
import Foundation

extension DriverManager {
    // MARK: - PTP Master Clock Source
    //
    // This is the one piece of PTP master configuration that's real, not
    // mock: it reads/writes the same ptp_master.json file
    // PTPMasterSettingsManager reads in the driver (NetworkEngine/PTP/
    // PTPMasterSettings.h) — same directory convention as streams.json
    // (configURL in DriverManager.swift), different filename. Takes effect on
    // the driver's next start (PTPClock's constructor loads it once, at
    // construction), not live — there's no running-driver IPC channel for that
    // yet.

    struct PTPClockSourceOption: Identifiable, Equatable {
        let id: String  // "internal", or the device's UID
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
    // and discovery routing in DriverManager+ActivationAndDiscovery.swift, and
    // for the same reason: the driver reads this from inside coreaudiod, whose
    // HOME is not the logged-in user's, so a copy under ~/Library would never
    // be seen.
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
        guard
            AudioObjectGetPropertyDataSize(
                AudioObjectID(kAudioObjectSystemObject),
                &propertyAddress, 0, nil, &dataSize) == noErr
        else {
            return options
        }
        let deviceCount = Int(dataSize) / MemoryLayout<AudioDeviceID>.size
        var devices = [AudioDeviceID](repeating: 0, count: deviceCount)
        guard
            AudioObjectGetPropertyData(
                AudioObjectID(kAudioObjectSystemObject),
                &propertyAddress, 0, nil, &dataSize, &devices) == noErr
        else {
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
                let uid = uidRef?.takeRetainedValue() as String?
            else { continue }

            var nameAddr = AudioObjectPropertyAddress(
                mSelector: kAudioObjectPropertyName,
                mScope: kAudioObjectPropertyScopeGlobal,
                mElement: kAudioObjectPropertyElementMain
            )
            var nameRef: Unmanaged<CFString>? = nil
            var nameSize = UInt32(MemoryLayout<Unmanaged<CFString>?>.size)
            let name: String
            if AudioObjectGetPropertyData(device, &nameAddr, 0, nil, &nameSize, &nameRef) == noErr,
                let n = nameRef?.takeRetainedValue() as String?
            {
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
            if AudioObjectGetPropertyData(
                device, &manufacturerAddr, 0, nil,
                &manufacturerSize, &manufacturerRef) == noErr,
                let m = manufacturerRef?.takeRetainedValue() as String?
            {
                manufacturer = m
            }
            let isAvidHD =
                manufacturer.localizedCaseInsensitiveContains("avid")
                || manufacturer.localizedCaseInsensitiveContains("digidesign")

            options.append(
                PTPClockSourceOption(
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
        return [options[0]]
            + options.dropFirst().sorted {
                $0.name.localizedStandardCompare($1.name) == .orderedAscending
            }
    }

    /// The ptpEnabled the text names, read as the driver reads it (JsonFields.cpp):
    /// the first literal true or false after the key, with ASCII blanks only
    /// between them; nil when the text names none.
    static func ptpEnabledNamedInText(_ data: Data) -> Bool? {
        let text = String(decoding: data, as: UTF8.self)
        guard
            let regex = try? NSRegularExpression(
                pattern: #""ptpEnabled"[ \t\r\n\x{0B}\x{0C}]*:[ \t\r\n\x{0B}\x{0C}]*(true|false)"#),
            let match = regex.firstMatch(in: text, range: NSRange(text.startIndex..., in: text)),
            let range = Range(match.range(at: 1), in: text)
        else { return nil }
        return text[range] == "true"
    }

    /// Whether PTP is on when the settings file does not name it: on, except
    /// for a profile that fixes this Mac as master, as the driver decides in
    /// withPTPEnabledDefault (PTPMasterSettings.cpp).
    var ptpEnabledUnlessNamed: Bool {
        Self.ptpEnabledDefault && activeCompatibilityProfile.ptpRole != .forcedMaster
    }

    /// The user sets PTP on or off: the value is named from now on and saved.
    func setPTPEnabledByUser(_ on: Bool) {
        ptpEnabled = on
        ptpEnabledNamed = true
        savePTPMasterSettings()
    }

    /// The profile changed: an unnamed PTP default follows it.
    func profileDidChange() {
        if !ptpEnabledNamed { ptpEnabled = ptpEnabledUnlessNamed }
    }

    /// Loads the persisted choice. A missing file gets the profile's default
    /// for PTP and master capability off. Reads the compatibility profile
    /// first, which decides the default.
    func loadPTPMasterSettings() {
        let path = Self.ptpMasterConfigPath
        // A stat that fails for any reason but a missing file still means a file is there.
        var info = stat()
        let fileExists = stat(path, &info) == 0 || errno != ENOENT
        let data = FileManager.default.contents(atPath: path)
        guard let data,
            let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any]
        else {
            ptpMasterCapable = false
            // A file that is missing names nothing; one that cannot be read is off.
            let named: Bool?
            if !fileExists {
                named = nil
            } else if let data {
                named = Self.ptpEnabledNamedInText(data)
            } else {
                named = false
            }
            ptpEnabledNamed = named != nil
            ptpEnabled = named ?? ptpEnabledUnlessNamed
            ptpClockSourceKind = "internal"
            ptpLockToDeviceUID = ""
            return
        }
        ptpMasterCapable = obj["masterCapable"] as? Bool ?? false
        ptpClockSourceKind = obj["clockSourceKind"] as? String ?? "internal"
        // The value and the mark come from the text, as the driver reads them.
        let named = Self.ptpEnabledNamedInText(data)
        ptpEnabledNamed = named != nil
        ptpEnabled = named ?? ptpEnabledUnlessNamed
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
        var obj: [String: Any] = [
            "version": "1.0",
            "masterCapable": ptpMasterCapable,
            "clockSourceKind": ptpClockSourceKind,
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
        // Left out while the file does not name it, so the driver applies its
        // profile default rather than a value this file would fix.
        if ptpEnabledNamed { obj["ptpEnabled"] = ptpEnabled }
        writeConfigWithPrivileges(
            obj, to: Self.ptpMasterConfigPath,
            failureTitle: "Save Failed",
            failureVerb: "save the PTP clock source setting")
    }
}
