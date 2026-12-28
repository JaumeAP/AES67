//
// SAPSilence.h
// AES67 macOS Driver
//
// For how long a host has said nothing of a session while it was heard, and
// when that is too long. A session its host went silent about, with another in
// its place, cannot wait for the timeout of an hour (SAPSessionTimeout.h).
//
#pragma once

#include "NetworkEngine/Discovery/SAPSessionTimeout.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>

namespace AES67 {

/// The silence of one session. It is too long when it passes three of the
/// intervals the session is announced at, and 90 s at least.
///
/// It counts only while the host is heard, or a cable that was out would end
/// whatever is not the first to be heard again. What shows that the host is
/// heard is that it announces something, and each of those times counts for one
/// interval at most: however long nothing arrived, that is one announcement
/// that may have been missed. So it takes four of them at least.
///
/// The interval is the longest of the last four. RFC 2974 sec 3.1 moves each
/// announcement by up to a third of the period either way, so one interval may
/// be twice the one before. Until four are known it is the predicted period at
/// least.
class SAPSilence {
public:
    explicit SAPSilence(std::chrono::steady_clock::time_point firstAnnounced)
        : announcedAt_(firstAnnounced) {}

    /// The session was announced again.
    void end(std::chrono::steady_clock::time_point now) {
        silence_ = {};
        const auto interval = now - announcedAt_;
        if (interval < kOneAnnouncement) return;
        announcedAt_ = now;
        intervals_[known_ % intervals_.size()] = interval;
        ++known_;
    }

    /// The host announced something else, `sinceHeard` after whatever it was
    /// heard to announce before that.
    void goOn(std::chrono::steady_clock::duration sinceHeard, std::chrono::seconds period) {
        silence_ += std::clamp(sinceHeard, std::chrono::steady_clock::duration{0}, interval(period));
    }

    /// `period` is what SAPSessionTimeout predicts, here as in goOn().
    bool isTooLong(std::chrono::seconds period) const {
        return silence_ > kSapIntervalsMissed * interval(period);
    }

private:
    /// Packets of a session within this time are one announcement: some hosts
    /// send it to each SAP group, seconds apart. An interval that is really
    /// shorter makes no difference, being less than kUsualSapInterval.
    static constexpr std::chrono::seconds kOneAnnouncement{10};

    std::chrono::steady_clock::duration interval(std::chrono::seconds period) const {
        auto longest = *std::max_element(intervals_.begin(), intervals_.end());
        if (known_ < intervals_.size()) longest = std::max<decltype(longest)>(longest, period);
        // No more than three periods: the limit has to come before the timeout,
        // which is ten.
        return std::clamp<decltype(longest)>(longest, kUsualSapInterval, 3 * period);
    }

    std::chrono::steady_clock::time_point announcedAt_;
    std::chrono::steady_clock::duration silence_{};
    std::array<std::chrono::steady_clock::duration, 4> intervals_{};
    size_t known_{0};  ///< how many intervals there have been
};

} // namespace AES67
