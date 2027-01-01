//
// DriverManager+AmplifierUnit.swift
// AES67 Manager
// Which unit of a chained installation the driver feeds
//

import Foundation

extension DriverManager {
    // MARK: - Amplifier Unit
    //
    // Which physical unit in a chained Dolby Atmos Connect installation
    // this driver is feeding. Mirrors NetworkEngine/AmplifierUnitSettings.h
    // — same file both processes read/write (amplifier_unit.json). Only
    // meaningful when the active profile's maxUnits > 1; the driver clamps
    // whatever it reads to that, so a stale value can't affect a
    // single-unit profile.
    //
    // Each unit carries the next consecutive block of channels, which on
    // the wire means the next block of source UDP ports — so selecting
    // unit 2 shifts this driver's TX flows to that unit's ports rather
    // than changing anything about the audio itself.

    static let maxPlayoutDelaySamples = 4800  // 100 ms at 48 kHz

    /// Units the active profile allows, as a range for the picker.
    var amplifierUnitChoices: [Int] {
        Array(1...max(1, activeCompatibilityProfile.maxUnits))
    }

    /// The recorded channel count of unit at chain position `index` (0-based),
    /// or 0 meaning "unset — same width as this driver's output".
    func precedingUnitChannel(_ index: Int) -> Int {
        (index >= 0 && index < chainUnitChannels.count) ? chainUnitChannels[index] : 0
    }

    /// Set a chain position's unit size (0 = same as this driver's output) and
    /// persist. Pads the array so earlier positions stay addressable.
    func setPrecedingUnitChannel(_ index: Int, _ channels: Int) {
        guard index >= 0 else { return }
        while chainUnitChannels.count <= index { chainUnitChannels.append(0) }
        chainUnitChannels[index] = channels
        saveAmplifierUnit()
    }

    /// Sizes a chain unit may be set to: the real Dolby amplifier widths.
    /// 0 is offered as "same as output" (the uniform default).
    static let chainUnitSizeChoices: [Int] = [0, 16, 24, 32]

    /// Ordinal label for a chained-unit position — "1st", "2nd", "3rd" — so
    /// the unit selector reads as first/second/third rather than bare numbers.
    static func amplifierUnitLabel(_ n: Int) -> String {
        switch n {
        case 1: return "1st"
        case 2: return "2nd"
        case 3: return "3rd"
        default: return "\(n)th"
        }
    }

    // Same file convention and same privileged path as the device-active
    // flag in DriverManager+ActivationAndDiscovery.swift, and for the same
    // reason: the driver reads this from inside
    // coreaudiod, whose HOME is not the logged-in user's, so a copy under
    // ~/Library would never be seen.
    private static let amplifierUnitConfigPath =
        "/Library/Application Support/AES67Driver/amplifier_unit.json"

    func loadAmplifierUnit() {
        // Read the two values independently — they share this file but are
        // unrelated, and a bad/absent unit index must not throw away a valid
        // playout delay (which is what a single guard covering both did).
        // Mirrors the C++ side, where loadPlayoutDelay() reads its field
        // without regard to the unit index.
        let obj =
            FileManager.default.contents(atPath: Self.amplifierUnitConfigPath)
            .flatMap { try? JSONSerialization.jsonObject(with: $0) as? [String: Any] } ?? [:]

        if let unit = obj["unitIndex"] as? Int, (1...3).contains(unit) {
            amplifierUnit = unit
        } else {
            amplifierUnit = 1
        }

        if let chain = obj["chainUnitChannels"] as? [Int] {
            chainUnitChannels = chain
        } else {
            chainUnitChannels = []
        }

        if let delay = obj["playoutDelaySamples"] as? Int,
            (0...Self.maxPlayoutDelaySamples).contains(delay)
        {
            playoutDelaySamples = delay
        } else {
            playoutDelaySamples = 0
        }
    }

    func saveAmplifierUnit() {
        let obj: [String: Any] = [
            "version": "1.0",
            "unitIndex": amplifierUnit,
            "chainUnitChannels": chainUnitChannels,
            "playoutDelaySamples": playoutDelaySamples,
        ]
        writeConfigWithPrivileges(
            obj, to: Self.amplifierUnitConfigPath,
            failureTitle: "Save Failed",
            failureVerb: "save the amplifier unit")
    }

    /// The source UDP ports this driver's TX flows will use for the
    /// currently selected unit and output channel count, or an empty array
    /// when the active profile doesn't use per-flow source ports. Mirrors
    /// StreamManager::createTxStreamFlows()'s own arithmetic so the
    /// parameters window can show what will actually go on the wire rather
    /// than a generic description of it.
    func txSourcePorts(destinationPort: Int) -> [Int] {
        let profile = activeCompatibilityProfile
        guard profile.usesFixedMulticastPerFlowSourcePort else { return [] }
        let channels = totalTxChannelCount
        let flowsPerUnit = (channels + 7) / 8
        let unit = min(amplifierUnit, profile.maxUnits)
        // Offset = the real sum of the PRECEDING units' flows, each unit
        // possibly a different size (mirrors AmplifierUnitSettings::
        // flowOffsetForUnit). Unknown positions fall back to this driver's
        // own width.
        var offset = 0
        for i in 0..<(unit - 1) {
            let ch =
                (i < chainUnitChannels.count && chainUnitChannels[i] > 0)
                ? chainUnitChannels[i] : channels
            offset += (ch + 7) / 8
        }
        // Only ports the driver would actually use — it rolls back a flow
        // whose source port would exceed 65535 (createTxStreamFlows), so
        // showing higher ones here would misrepresent what goes on the wire.
        return (0..<flowsPerUnit)
            .map { destinationPort + 1 + offset + $0 }
            .filter { $0 <= 0xFFFF }
    }
}
