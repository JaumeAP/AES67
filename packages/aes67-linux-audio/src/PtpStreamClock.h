//
// PtpStreamClock.h
// AES67 Linux audio
//
// A PTP slave in this program, the one the macOS driver runs. It measures how
// far this host's clock is from the grandmaster's and moves neither: the
// reference is the host's clock with that taken off, which is the grandmaster's
// own timescale whichever it is, TAI, UTC or one of its own.
//
#pragma once

#include "NetworkEngine/PTP/PTPSlave.h"
#include "StreamClock.h"

#include <chrono>
#include <string>

namespace AES67::LinuxAudio {

class PtpStreamClock final : public StreamClock {
public:
    explicit PtpStreamClock(PTPSlaveConfig config);
    ~PtpStreamClock() override;

    void tick() override;
    ClockStatus status() const override { return status_; }
    Reference reference() override;

private:
    PTPSlave slave_;
    ClockStatus status_;
    std::chrono::steady_clock::time_point nextStart_{};
};

}  // namespace AES67::LinuxAudio
