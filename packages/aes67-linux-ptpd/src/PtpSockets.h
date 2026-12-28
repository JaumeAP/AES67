//
// PtpSockets.h
// AES67 Linux PTP daemon
// The two UDP sockets a PTP port lives on, and the hardware timestamps the
// NIC takes on them.
//
// Everything Linux-specific about sending and receiving is here: the
// multicast joins, SO_TIMESTAMPING, the SIOCSHWTSTAMP that turns the NIC's
// stamping on, and the error queue a transmit timestamp comes back through.
// The messages themselves are PtpWire.h, which knows none of it.
//
#pragma once

#include "PtpTransport.h"

#include <array>
#include <cstdint>
#include <string>

namespace AES67::LinuxPtpd {

class PtpSockets : public PtpTransport {
public:
    PtpSockets() = default;
    ~PtpSockets() override;

    PtpSockets(const PtpSockets&) = delete;
    PtpSockets& operator=(const PtpSockets&) = delete;

    /// Binds 319 and 320, joins the PTP group on `interfaceName` and asks the
    /// NIC to timestamp PTP v2 events. `error` carries why on false.
    ///
    /// Turning the NIC's stamping on needs CAP_NET_ADMIN; without it this
    /// fails rather than falling back, because a master whose timestamps come
    /// from the kernel instead of the wire is a master that lies about when it
    /// sent. `allowSoftwareTimestamps` is the deliberate opt-out, for a board
    /// whose driver offers nothing better.
    bool open(const std::string& interfaceName, bool allowSoftwareTimestamps,
              std::string& error);
    void close();

    int eventFd() const { return eventFd_; }
    int generalFd() const { return generalFd_; }

    // PtpTransport.
    const std::array<uint8_t, 6>& mac() const override { return mac_; }
    bool hardwareTimestamps() const override { return hardwareTimestamps_; }
    bool linkUp() const override;
    bool restartStamping(std::string& error) override;
    bool sendEvent(const uint8_t* data, size_t length, std::string& error) override;
    bool transmitTimestamp(uint16_t& sequenceId, uint64_t& transmitTimeNs) override;
    bool sendGeneral(const uint8_t* data, size_t length, std::string& error) override;
    bool receive(Channel channel, uint8_t* buffer, size_t capacity, size_t& length,
                 uint64_t& receiveTimeNs) override;

private:
    bool openOne(uint16_t port, int& fd, std::string& error);
    bool enableHardwareTimestamping(std::string& error) const;
    bool sendTo(int fd, uint16_t port, const uint8_t* data, size_t length,
                std::string& error);
    /// One datagram or one stamp, with its time if the clock in use gave one.
    bool readMessage(int fd, int flags, uint8_t* buffer, size_t capacity, size_t& length,
                     uint64_t& timeNs) const;

    int eventFd_ = -1;
    int generalFd_ = -1;
    std::string interfaceName_;
    unsigned int interfaceIndex_ = 0;
    uint32_t interfaceAddress_ = 0;  ///< network order
    std::array<uint8_t, 6> mac_{};
    bool hardwareTimestamps_ = false;
};

}  // namespace AES67::LinuxPtpd
