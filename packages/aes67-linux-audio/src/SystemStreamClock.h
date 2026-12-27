//
// SystemStreamClock.h
// AES67 Linux audio
//
// The system's clock, for a host that something else already holds to the
// grandmaster: ptp4l with phc2sys, as a rule.
//
// PTP counts TAI and the system UTC, which is 37 s behind since 2017. When the
// kernel knows how many seconds (phc2sys tells it), that is what is added;
// otherwise the number from the configuration is.
//
#pragma once

#include "Settings.h"
#include "StreamClock.h"

#include <atomic>
#include <functional>

namespace AES67::LinuxAudio {

/// What the kernel says of its own clock.
struct KernelClock {
    bool synchronised{false};  ///< something disciplines it (STA_UNSYNC is clear)
    int taiOffset{0};          ///< TAI less UTC in seconds, 0 when nobody said
};

/// adjtimex(2) on Linux. Elsewhere it is never synchronised.
KernelClock readKernelClock();

class SystemStreamClock final : public StreamClock {
public:
    explicit SystemStreamClock(const ClockSettings& settings,
                               std::function<KernelClock()> kernel = readKernelClock);

    void tick() override;
    ClockStatus status() const override { return status_; }
    Reference reference() override;

private:
    ClockSettings settings_;
    std::function<KernelClock()> kernel_;
    ClockStatus status_;
    std::atomic<bool> locked_{false};
    std::atomic<int64_t> taiOffsetNs_{0};
};

}  // namespace AES67::LinuxAudio
