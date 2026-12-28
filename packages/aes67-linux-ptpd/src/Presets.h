//
// Presets.h
// AES67 Linux PTP daemon
// The ways of running this daemon that have a name.
//
// A preset is a profile of the shared table (packages/aes67-profiles), which
// has the rates, and the two numbers that are this box's and not the
// network's: how it ranks among the masters and how near to its reference it
// has to be before it calls itself locked.
//
#pragma once

#include "Profiles/PtpIntervals.h"
#include "Profiles/PtpProfiles.h"

#include <cstdint>
#include <string>

namespace AES67::LinuxPtpd {

struct Preset {
    const char* name;
    const PtpProfile* profile;
    uint8_t priority1;
    int64_t lockWindowNs;
};

inline constexpr Preset kPresets[] = {
    {"default", &kPtpAes67MediaProfile, 128, 100},
    /// One Sync a second and an Announce every two, for old or crowded gear.
    {"conservative", &kPtpDefaultProfile, 128, 100},
    /// Sixteen Sync a second, for a network that is well kept.
    {"tight", &kPtpAes67TightProfile, 128, 50},
    /// Quiet while any other master of ordinary priority is there.
    {"standby", &kPtpAes67MediaProfile, 200, 100},
};

/// Why this daemon cannot be a master of a profile, or nullptr if it can.
constexpr const char* whyNotServed(const PtpProfile& profile) {
    // Zero is what the shared conversion returns for an exponent outside the
    // range 1588 allows, and to pace a send loop by it is to send as fast as
    // the loop turns.
    if (ptpLogIntervalToNanoseconds(profile.settings.logSyncInterval) == 0 ||
        ptpLogIntervalToNanoseconds(profile.settings.logAnnounceInterval) == 0) {
        return "it has an interval that this daemon cannot send at";
    }
    if (profile.settings.majorSdoId != 0) {
        return "it measures the peer delay, and this port does the end-to-end one only";
    }
    return nullptr;
}

/// Every preset can be served, and all in one domain: the preset can change
/// while the port runs, and the port stays in the domain it is in.
constexpr bool presetsAreSound() {
    for (const Preset& preset : kPresets) {
        if (whyNotServed(*preset.profile) != nullptr) return false;
        if (preset.profile->settings.domainNumber != kPresets[0].profile->settings.domainNumber) {
            return false;
        }
    }
    return true;
}
static_assert(presetsAreSound());

/// By name, or nullptr.
inline const Preset* presetByName(const std::string& name) {
    for (const Preset& preset : kPresets) {
        if (name == preset.name) return &preset;
    }
    return nullptr;
}

}  // namespace AES67::LinuxPtpd
