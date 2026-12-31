//
// PTPRoleConstraint.h
// AES67 profiles
// The PTP role a compatibility profile fixes, on its own so that a clock can
// take it without the whole profile table.
//
#pragma once

namespace AES67 {

/// Which PTP role THIS driver must take when talking to the gear a profile
/// describes. Always from our own point of view, same as ProfileDirection.
/// Unlike ProfileDirection this isn't enforced by StreamManager — the PTP
/// arbitrator (PTPArbitrator/PTPDInterface) isn't wired into the real
/// driver path yet (see NetworkEngine/PTP/PTPArbitrator.h), so today this is
/// consulted by ManagerApp only, to lock the "Act as PTP master" toggle
/// (PTPDiagnosticView) to the right value and grey it out.
enum class PTPRoleConstraint {
    Any,           ///< No restriction — BMCA decides (AES67, RAVENNA, ST2110-30, Dante).
    ForcedSlave,   ///< This driver must always be PTP slave under this profile.
                   ///< CP850.
    ForcedMaster,  ///< This driver must always be PTP master under this profile.
                   ///< DAC3202.
};

/// The name a role is written under (ptp_applied.json), the one ManagerApp reads.
inline const char* ptpRoleName(PTPRoleConstraint role) {
    switch (role) {
        case PTPRoleConstraint::ForcedMaster: return "ForcedMaster";
        case PTPRoleConstraint::ForcedSlave: return "ForcedSlave";
        case PTPRoleConstraint::Any: return "Any";
    }
    return "Any";
}

} // namespace AES67
