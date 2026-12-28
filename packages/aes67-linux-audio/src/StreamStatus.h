//
// StreamStatus.h
// AES67 Linux audio
//
// How one stream is doing, for the log and for the status page.
//
#pragma once

#include "StreamMeter.h"

#include <cstdint>
#include <string>

namespace AES67::LinuxAudio {

struct StreamStatus {
    std::string name;
    std::string state;     ///< "waiting", "receiving", "silent", "sending", "failed"
    std::string error;     ///< the last thing that went wrong, or why it waits
    std::string address;   ///< "239.1.2.3:5004", empty while not known
    std::string format;    ///< "L24/48000/2, 48 frames"
    uint64_t packets{0};
    uint64_t lost{0};
    uint64_t refused{0};   ///< came and were not what was described, or could not be sent
    uint64_t late{0};      ///< out of order, or no longer of use
    uint64_t interruptions{0};
    double driftPpm{0.0};
    uint32_t fill{0};
    uint32_t target{0};
};

/// What the audio thread knows of it.
inline void addMeter(StreamStatus& status, const StreamMeter& meter) {
    status.interruptions = meter.restarts.load(std::memory_order_relaxed);
    status.driftPpm = static_cast<double>(meter.driftPpm.load(std::memory_order_relaxed));
    status.fill = meter.fill.load(std::memory_order_relaxed);
    status.target = meter.target.load(std::memory_order_relaxed);
}

}  // namespace AES67::LinuxAudio
