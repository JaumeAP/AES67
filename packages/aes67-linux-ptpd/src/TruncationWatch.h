//
// TruncationWatch.h
// AES67 Linux PTP daemon
// The only trace that a slave of PTP 2.1 leaves on a Compute Module 5.
//
// The PHY of that board puts the time of arrival into every PTP 2.0 event it
// receives, eight octets of it after the header, and the driver takes them out
// again. A PTP 2.1 event the PHY does not know and leaves as it was, and the
// driver takes eight octets out of it all the same. The datagram is then
// shorter than its own headers say and the kernel drops it: no socket sees it,
// and all there is to count is the kernel's IpExt InTruncatedPkts, which
// belongs to the whole machine.
//
#pragma once

#include <chrono>
#include <cstdint>
#include <string>

namespace AES67::LinuxPtpd {

class TruncationWatch {
public:
    /// Counts from now on.
    explicit TruncationWatch(std::string path = "/proc/net/netstat");

    /// How many packets have been dropped for being cut short. Whatever cannot
    /// be read counts for nothing.
    uint64_t count();

    /// Counts again when a second has gone by since it last did here. True the
    /// one time there are first any: when to warn of them.
    bool poll(std::chrono::steady_clock::time_point now);

    /// What the last poll() found.
    uint64_t polled() const { return polled_; }

private:
    bool read(uint64_t& value) const;

    std::string path_;
    uint64_t atStart_ = 0;
    uint64_t last_ = 0;
    uint64_t polled_ = 0;
    std::chrono::steady_clock::time_point nextPoll_{};
};

}  // namespace AES67::LinuxPtpd
