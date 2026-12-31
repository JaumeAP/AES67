//
// DriverManager+CompatibilityProfile.swift
// AES67 Manager
// The compatibility profiles and the one that is chosen
//

import Foundation

extension DriverManager {
    // MARK: - Compatibility Profile
    //
    // Which flavour of AoIP gear the driver is being pointed at. Mirrors
    // Profiles/CompatibilityProfile.h — same file both processes
    // read/write (compatibility_profile.json). The driver reads it when
    // Core Audio constructs the device and applies it to every stream added
    // from then on, so a change takes effect on the next start.
    //
    // Selecting a profile only ever NARROWS what the driver accepts. It is
    // not a conformance claim: each profile carries its own caveats, shown
    // in the UI, about what it can't enforce.

    /// Mirrors CompatibilityProfile's ProfileDirection (CompatibilityProfile.h)
    /// — always from THIS driver's own point of view. .receiveOnly means we
    /// may receive from the remote device, never transmit to it.
    enum ProfileDirection {
        case any, receiveOnly, transmitOnly
    }

    /// Mirrors CompatibilityProfile's PTPRoleConstraint (CompatibilityProfile.h)
    /// — always from THIS driver's own point of view. Not enforced by the
    /// driver today (the PTP arbitrator isn't wired into the real driver
    /// path yet); this only locks the "Act as PTP master" toggle
    /// (PTPDiagnosticView) to the right value while the profile is active.
    enum PTPRoleConstraint {
        case any, forcedSlave, forcedMaster
    }

    struct CompatibilityProfileOption: Identifiable, Equatable {
        let id: String       // matches CompatibilityProfile::kindToString()
        let name: String
        let caveats: String
        /// True when the C++ profile pins PTP domain to fixedDomain — the
        /// AddStreamView Stepper is disabled and forced to that value in
        /// that case, editable 0–127 otherwise.
        let domainIsFixed: Bool
        let fixedDomain: Int
        /// Factory-default PTP domain this profile's real-world gear ships
        /// with, or -1 if none is documented. Meaningless when
        /// domainIsFixed is true. Unlike fixedDomain this is a starting
        /// point, not a lock: AddStreamView's Stepper pre-fills with this
        /// value but stays freely editable 0–127 — installers routinely
        /// pick a different domain per auditorium (e.g. 109, 110, 111,
        /// 112 for four screens on the same network) to avoid collisions.
        let recommendedPtpDomain: Int
        /// Which way this driver may talk to the described gear. AddStreamView
        /// (RX only) disables itself under .transmitOnly.
        let direction: ProfileDirection
        /// Aggregate channel ceiling in the allowed direction, 0 = unlimited.
        let maxTotalChannels: Int
        /// Which PTP role this driver must take under this profile. The
        /// "Act as PTP master" toggle is disabled and forced to match when
        /// this isn't .any.
        let ptpRole: PTPRoleConstraint
        /// How many units of this gear may be chained in one auditorium,
        /// each taking the next consecutive channel group (Dolby Atmos
        /// Connect: up to 3 without a switch). 1 = the amplifier-unit
        /// selector is meaningless and stays disabled.
        let maxUnits: Int
        /// Factory-default destination multicast address, or "" if none is
        /// documented. Informational, same as recommendedPtpDomain.
        let recommendedMulticastAddress: String
        /// Factory-default DSCP marking, or -1 if none is documented.
        let recommendedDscp: Int
        /// Sample rates this profile accepts, for display in the
        /// parameters window.
        let allowedSampleRates: [Int]
        /// Packet times this profile accepts, in MICROSECONDS — mirrors
        /// CompatibilityProfile::allowedPtimesUs. Microseconds because
        /// sub-millisecond values are real (ST 2110-30 Levels B and C are
        /// 125 us) and can't be held as integer milliseconds.
        let allowedPtimesUs: [Int]
        /// Encodings this profile accepts.
        let allowedEncodings: [String]
        /// True when this profile uses Dolby's fixed-multicast /
        /// stepped-source-port flow addressing rather than the AES67/Dante
        /// address-stepping convention.
        let usesFixedMulticastPerFlowSourcePort: Bool
        /// Multicast prefix streams must fall inside ("239.69" for Dante),
        /// or "" when any valid multicast address is accepted.
        let requiredMulticastPrefix: String
        /// True for "Dolby LAN": the driver auto-detects Dolby elements on the
        /// network (passive PTP) and shows them on the Inputs/Outputs tabs to
        /// drive the channel layout. Plain "Dolby" leaves it false — same
        /// minimal parameters, configured by hand. Default false so the other
        /// profiles' initialisers don't need to name it.
        var usesLanAutoDetection: Bool = false
        /// Menu group this profile belongs to, or nil for a top-level entry.
        /// All Dolby profiles set "Dolby" so the selection menu nests them in
        /// one submenu.
        var group: String? = nil

        static func == (lhs: CompatibilityProfileOption, rhs: CompatibilityProfileOption) -> Bool {
            lhs.id == rhs.id
        }
    }

    /// Must stay in step with CompatibilityProfile::all() on the C++ side —
    /// there's no shared header across the language boundary.
    static let compatibilityProfiles: [CompatibilityProfileOption] =
        compatibilityProfilesGeneric + compatibilityProfilesDolby

    // Split in two so the Swift type-checker infers each smaller array
    // literal in reasonable time (one big literal times out).
    private static let compatibilityProfilesGeneric: [CompatibilityProfileOption] = [
        .init(id: "aes67",
              name: "AES67",
              caveats: "Baseline. Accepts the three sample rates AES67 names; the device "
                     + "itself declares more (up to 384 kHz), which other AES67 gear may refuse. "
                     + "PTP domain fixed at 0.",
              domainIsFixed: true, fixedDomain: 0, recommendedPtpDomain: -1,
              direction: .any, maxTotalChannels: 0, ptpRole: .any,
              maxUnits: 1, recommendedMulticastAddress: "", recommendedDscp: -1,
              allowedSampleRates: [44100, 48000, 96000], allowedPtimesUs: [1000],
              allowedEncodings: ["L16", "L24"],
              usesFixedMulticastPerFlowSourcePort: false, requiredMulticastPrefix: ""),
        .init(id: "ravenna",
              name: "RAVENNA",
              caveats: "A true AES67 superset on receive: accepts RAVENNA's full sample-rate "
                     + "set (44.1–384 kHz) and any packet time, so a RAVENNA source is not "
                     + "rejected for using a rate or ptime AES67 doesn't name. Up to 64 "
                     + "channels in one flow, as far as they fit in a 1500-byte frame: 64 "
                     + "channels of L24 need a packet time of 125 µs, and at 1 ms ten fit. "
                     + "Only L16/L24 are decoded (RAVENNA's L32 is not). Transmit still emits "
                     + "1 ms L24, so its own flows carry up to ten channels at 48 kHz. "
                     + "RAVENNA's Bonjour discovery and stream redundancy are not implemented.",
              domainIsFixed: false, fixedDomain: 0, recommendedPtpDomain: 0,
              direction: .any, maxTotalChannels: 0, ptpRole: .any,
              maxUnits: 1, recommendedMulticastAddress: "", recommendedDscp: 46,
              allowedSampleRates: [44100, 48000, 88200, 96000, 176400, 192000, 352800, 384000], allowedPtimesUs: [],
              allowedEncodings: ["L16", "L24"],
              usesFixedMulticastPerFlowSourcePort: false, requiredMulticastPrefix: ""),
        .init(id: "st2110-30",
              name: "SMPTE ST 2110-30 (Level A)",
              caveats: "The mandatory level, and the safe common ground: gear claiming any "
                     + "higher level must support this one too. 48 kHz, 1 ms packets, up to 8 "
                     + "channels per stream. Pick Level B instead for 125 µs packets. ST "
                     + "2110-30 also requires stricter PTP than AES67, and this driver's PTP "
                     + "has never been verified against a real grandmaster. Selecting this "
                     + "profile enforces the parameters it can check; it is not a conformance "
                     + "claim.",
              domainIsFixed: false, fixedDomain: 0, recommendedPtpDomain: -1,
              direction: .any, maxTotalChannels: 0, ptpRole: .any,
              maxUnits: 1, recommendedMulticastAddress: "", recommendedDscp: -1,
              allowedSampleRates: [48000], allowedPtimesUs: [1000],
              allowedEncodings: ["L16", "L24"],
              usesFixedMulticastPerFlowSourcePort: false, requiredMulticastPrefix: ""),
        .init(id: "st2110-30-b",
              name: "SMPTE ST 2110-30 (Level B)",
              caveats: "Level A's constraints at a 125 µs packet time: 48 kHz, up to 8 channels "
                     + "per stream. Only choose this if the receiving gear actually claims "
                     + "Level B — a Level A device must not be sent 125 µs packets, and Level A "
                     + "is what everything supports. This driver's transmitter emits whatever "
                     + "packet time the stream asks for, so 125 µs is reachable, but it has "
                     + "never been tested against real Level B gear. Level C (64 channels in "
                     + "one stream) and AX/BX/CX (96 kHz) are not offered. Same PTP caveat as "
                     + "Level A. Not a conformance claim.",
              domainIsFixed: false, fixedDomain: 0, recommendedPtpDomain: -1,
              direction: .any, maxTotalChannels: 0, ptpRole: .any,
              maxUnits: 1, recommendedMulticastAddress: "", recommendedDscp: -1,
              allowedSampleRates: [48000], allowedPtimesUs: [125],
              allowedEncodings: ["L16", "L24"],
              usesFixedMulticastPerFlowSourcePort: false, requiredMulticastPrefix: ""),
        .init(id: "dante",
              name: "Dante (AES67 mode)",
              caveats: "Requires the Dante device to have AES67 mode explicitly enabled — this "
                     + "app can't do that remotely, it's a setting on the Dante hardware itself "
                     + "(Dante Controller). Dante natively syncs with PTPv1; AES67 mode is what "
                     + "switches it to PTPv2, which is what this driver speaks, on a fixed "
                     + "domain 0. AES67 mode is narrower than AES67 itself: 48 kHz only "
                     + "(whatever the device runs natively), L24 only, 1 ms packets, port 5004. "
                     + "Enforces the 239.69.0.0/16 multicast range — that prefix is Dante's "
                     + "factory default and is configurable in Dante Controller, so a site that "
                     + "has moved it should use the AES67 baseline profile instead. Dante marks "
                     + "audio DSCP EF/46 and PTP CS7/56, where standard AES67 gear marks PTP 46 "
                     + "— a documented QoS conflict to watch for on shared networks, though "
                     + "this driver marks its own transmit traffic with Dante's audio "
                     + "value, 46.",
              domainIsFixed: true, fixedDomain: 0, recommendedPtpDomain: -1,
              direction: .any, maxTotalChannels: 0, ptpRole: .any,
              maxUnits: 1, recommendedMulticastAddress: "", recommendedDscp: 46,
              allowedSampleRates: [48000], allowedPtimesUs: [1000],
              allowedEncodings: ["L24"],
              usesFixedMulticastPerFlowSourcePort: false, requiredMulticastPrefix: "239.69"),
    ]

    private static let compatibilityProfilesDolby: [CompatibilityProfileOption] =
        [dolbyProfile] + dolbyModelProfiles + [dolbyLANProfile]

    // Per-model Dolby profiles, built by a function so each is a typed call
    // (an array literal of these times out the type-checker). Mirror of the
    // C++ makeDolbyModelProfile cases.
    private static let dolbyModelProfiles: [CompatibilityProfileOption] = [
        dolbyModelProfile(id: "dolby-dac3202", name: "Dolby DAC3202",          channels: 32, isOutput: true,  dscp: 46),
        dolbyModelProfile(id: "dolby-dma16",   name: "Dolby DMA (16-channel)", channels: 16, isOutput: true,  dscp: -1),
        dolbyModelProfile(id: "dolby-dma24",   name: "Dolby DMA (24-channel)", channels: 24, isOutput: true,  dscp: -1),
        dolbyModelProfile(id: "dolby-dma32",   name: "Dolby DMA (32-channel)", channels: 32, isOutput: true,  dscp: -1),
        dolbyModelProfile(id: "dolby-cp850",   name: "Dolby CP850",  channels: 64, isOutput: false, dscp: 46),
        dolbyModelProfile(id: "dolby-cp950",   name: "Dolby CP950",  channels: 16, isOutput: false, dscp: 46),
        dolbyModelProfile(id: "dolby-cp950a",  name: "Dolby CP950A", channels: 64, isOutput: false, dscp: 46),
    ]

    private static func dolbyModelProfile(id: String, name: String, channels: Int,
                                          isOutput: Bool, dscp: Int) -> CompatibilityProfileOption {
        let role: String = isOutput
            ? "This driver transmits to it and is forced PTP master"
            : "This driver receives from it and is forced PTP slave"
        return .init(
            id: id, name: name,
            caveats: "\(name): a specific Dolby model, chosen by hand. \(role), up to "
                + "\(channels) channels. Shared family parameters as the Dolby profile. For "
                + "automatic discovery instead of picking a model, use Autodetect.",
            domainIsFixed: false, fixedDomain: 0, recommendedPtpDomain: 109,
            direction: isOutput ? .transmitOnly : .receiveOnly,
            maxTotalChannels: channels,
            ptpRole: isOutput ? .forcedMaster : .forcedSlave,
            maxUnits: isOutput ? 3 : 1,
            recommendedMulticastAddress: "239.81.83.67", recommendedDscp: dscp,
            allowedSampleRates: [48000, 96000], allowedPtimesUs: [1000],
            allowedEncodings: ["L16", "L24"],
            usesFixedMulticastPerFlowSourcePort: true, requiredMulticastPrefix: "",
            usesLanAutoDetection: false, group: "Dolby")
    }

    // Each on its own typed constant: with the element type explicit the
    // Swift type-checker handles the long caveats concatenation quickly, where
    // the same elements inside an array literal time out.
    private static let dolbyProfile: CompatibilityProfileOption =
        .init(id: "dolby",
              name: "Generic",
              caveats: """
The minimal Dolby profile — the parameters common to every Dolby Atmos Connect device, for one unit you configure by hand: 48/96 kHz, 1 ms, L16/L24; PTP domain factory-default 109; destination multicast factory-default 239.81.83.67; the Atmos Connect wire scheme (one multicast address, fixed RTP destination port — pass 6517 — source port stepped per 8-channel flow); DSCP EF/46. Direction and PTP role are open — set them by how you configure the streams. For automatic discovery of Dolby gear and multi-unit chaining, use Autodetect. Not a conformance claim; PTP has never been verified against real Dolby hardware.
""",
                            domainIsFixed: false, fixedDomain: 0, recommendedPtpDomain: 109,
              direction: .any, maxTotalChannels: 0, ptpRole: .any,
              maxUnits: 1, recommendedMulticastAddress: "239.81.83.67", recommendedDscp: 46,
              allowedSampleRates: [48000, 96000], allowedPtimesUs: [1000],
              allowedEncodings: ["L16", "L24"],
              usesFixedMulticastPerFlowSourcePort: true, requiredMulticastPrefix: "",
              group: "Dolby")

    private static let dolbyLANProfile: CompatibilityProfileOption =
        .init(id: "dolby-lan",
              name: "Autodetect",
              caveats: """
Dolby with automatic discovery. The driver finds Dolby elements on the network by passive PTP observation and lists them on the Inputs and Outputs tabs; confirming each detected unit's model there sets its channel count, and the resolved total becomes the device's channel layout. A master peer is a processor feeding this driver (an input, e.g. CP850/CP950); a slave peer is an amplifier this driver feeds (an output, e.g. DAC3202/DMA). The up-to-three limit is OUTPUT-side only — the amplifiers this driver feeds; input sources are not capped by it. Same family parameters as the plain Dolby profile.
""",
                            domainIsFixed: false, fixedDomain: 0, recommendedPtpDomain: 109,
              direction: .any, maxTotalChannels: 0, ptpRole: .any,
              maxUnits: 3, recommendedMulticastAddress: "239.81.83.67", recommendedDscp: 46,
              allowedSampleRates: [48000, 96000], allowedPtimesUs: [1000],
              allowedEncodings: ["L16", "L24"],
              usesFixedMulticastPerFlowSourcePort: true, requiredMulticastPrefix: "",
              usesLanAutoDetection: true, group: "Dolby")

    var activeCompatibilityProfile: CompatibilityProfileOption {
        Self.compatibilityProfiles.first { $0.id == compatibilityProfileID }
            ?? Self.compatibilityProfiles[0]
    }

    // Same file convention and same privileged path as the device-active
    // flag in DriverManager+ActivationAndDiscovery.swift, and for the same
    // reason: the driver reads this from inside
    // coreaudiod, whose HOME is not the logged-in user's, so a copy under
    // ~/Library would never be seen.
    private static let compatibilityProfileConfigPath =
        "/Library/Application Support/AES67Driver/compatibility_profile.json"

    func loadCompatibilityProfile() {
        guard let data = FileManager.default.contents(atPath: Self.compatibilityProfileConfigPath),
              let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let rawId = obj["profile"] as? String else {
            compatibilityProfileID = "aes67"
            return
        }
        // Migrate the former per-model Dolby ids to the unified profile,
        // matching CompatibilityProfile::kindFromString on the driver side.
        let legacyDolby: Set<String> = ["cp850", "cp950", "dac3202", "dma"]
        let id = legacyDolby.contains(rawId) ? "dolby-lan" : rawId
        guard Self.compatibilityProfiles.contains(where: { $0.id == id }) else {
            // Unknown or missing falls back to the unrestricted baseline —
            // never to a profile that would start rejecting working streams.
            compatibilityProfileID = "aes67"
            return
        }
        compatibilityProfileID = id
    }

    func saveCompatibilityProfile() {
        let obj: [String: Any] = ["version": "1.0", "profile": compatibilityProfileID]
        writeConfigWithPrivileges(obj, to: Self.compatibilityProfileConfigPath,
                                  failureTitle: "Save Failed",
                                  failureVerb: "save the compatibility profile")
    }
}
