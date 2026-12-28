//
// SAPSessionTimeout.h
// AES67 macOS Driver
//
// How long a session announced over SAP is kept without being announced again.
// The one rule for the listener's list and for the directory.
//
#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <string>

namespace AES67 {

/// RFC 2974 sec 4: a session goes when it has not been announced for ten times
/// the announcement period or for one hour, whichever is the greater.
///
/// The period is predicted from all that is being announced, as sec 3.1 has the
/// announcers work it out: max(300 s, 8 * no_of_ads * ad_size / limit), with
/// 4000 bit/s for a limit. Add every session, and then ask. Most equipment
/// repeats far more often than that (kUsualSapInterval).
///
/// What is heard is anybody's to say, and with that the timeout of all, so it
/// has an end: that of a full list of the largest packets that sec 6
/// recommends, 1000 of 1000 bytes. Above it nobody keeps to the RFC.
class SAPSessionTimeout {
public:
    static constexpr std::chrono::seconds kLeast{3600};
    static constexpr std::chrono::seconds kMost{20000};  // 10 * 8 * 1000 * 1000 / 4000

    void add(const std::string& description) { bytes_ += kPacketOverhead + description.size(); }

    std::chrono::seconds value() const { return std::max(kLeast, kPeriods * period()); }

    /// The announcement period that is predicted.
    std::chrono::seconds period() const {
        return std::clamp(std::chrono::seconds(8 * bytes_ / kBandwidthLimit), kLeastPeriod,
                          std::chrono::seconds(kMost / kPeriods));
    }

private:
    static constexpr int kPeriods = 10;
    static constexpr std::chrono::seconds kLeastPeriod{300};
    static constexpr size_t kBandwidthLimit = 4000;  // bit/s
    /// The header with an IPv4 source, and "application/sdp" with its NUL.
    static constexpr size_t kPacketOverhead = 8 + 16;

    size_t bytes_{0};
};

/// How often most equipment announces a session.
inline constexpr std::chrono::seconds kUsualSapInterval{30};

/// How many announcements in a row have to be missing before a host that is
/// silent about a session counts as gone from it.
inline constexpr int kSapIntervalsMissed = 3;

} // namespace AES67
