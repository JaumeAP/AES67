//
// StatusFile.h
// AES67 Linux PTP daemon
// The state of the daemon as a small JSON file, for a program that watches it
// without reading its log. README.md has what the keys mean.
//
#pragma once

#include "PortStatus.h"

#include <chrono>
#include <cstdint>
#include <string>

namespace AES67::LinuxPtpd {

/// The text of the file. `counter` and `now` are how its reader knows that
/// the daemon is alive.
std::string statusJson(const PortStatus& status, uint64_t counter,
                       std::chrono::steady_clock::time_point now);

class StatusFile {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    explicit StatusFile(std::string path) : path_(std::move(path)) {}

    /// Writes the file if a second has gone by since the last time, or if
    /// something other than a measurement or a counter has changed.
    void update(const PortStatus& status, TimePoint now);

    /// Writes it now. Whoever reads it finds the old file or the new one,
    /// whole: it is written beside and renamed.
    bool write(const PortStatus& status, TimePoint now);

private:
    std::string path_;
    std::string lastState_;
    TimePoint nextWrite_{};
    uint64_t counter_ = 0;
    bool failed_ = false;
};

}  // namespace AES67::LinuxPtpd
