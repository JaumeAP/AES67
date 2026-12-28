//
// StreamClock.h
// AES67 Linux audio
//
// The clock what is sent is stamped with, and whose name the session
// descriptions give (RFC 7273). PtpStreamClock follows a grandmaster in this
// program; SystemStreamClock trusts the system's clock to follow one.
//
#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace AES67::LinuxAudio {

enum class ClockState {
    Unlocked,  ///< never locked
    Locked,
    Holdover   ///< was, and goes on at the host's own rate until it is again
};

struct ClockStatus {
    ClockState state{ClockState::Unlocked};
    std::string grandmaster;          ///< "00-1D-C1-FF-FE-12-34-56", or empty
    /// This host's clock less the grandmaster's. Not a measure of quality: 37 s
    /// is right for a grandmaster on TAI.
    std::optional<int64_t> offsetNs;
    std::string note;                 ///< what stands in the way, if anything
    /// How well the offset is followed: the standard deviation of the measured
    /// ones around it.
    std::optional<int64_t> deviationNs{};
};

class StreamClock {
public:
    /// As RTPTransmitter::ReferenceClock: nanoseconds of PTP time, or nothing
    /// while it is not locked, without blocking. Nothing either while a locked
    /// one is in doubt, which the eighth Sync after the clock was set ends at
    /// the latest, and which is no holdover.
    using Reference = std::function<std::optional<uint64_t>()>;

    virtual ~StreamClock() = default;

    /// Looks at how things are. The control thread's.
    virtual void tick() = 0;

    virtual ClockStatus status() const = 0;

    /// Good for as long as the clock lives.
    virtual Reference reference() = 0;
};

/// "00-1D-C1-FF-FE-12-34-56", the way RFC 7273 writes an EUI-64, from the way
/// PTPSlave does, "00:1d:c1:ff:fe:12:34:56".
std::string asRefclkIdentity(std::string identity);

/// The CLOCK_REALTIME of this host in nanoseconds since 1970, UTC.
int64_t systemNanoseconds();

}  // namespace AES67::LinuxAudio
