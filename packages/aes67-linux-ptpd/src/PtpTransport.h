//
// PtpTransport.h
// AES67 Linux PTP daemon
// What a PTP port needs from the network, as an interface: PtpSockets.h is
// the real one, and a test has one of its own.
//
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace AES67::LinuxPtpd {

class PtpTransport {
public:
    enum class Channel { Event, General };

    virtual ~PtpTransport() = default;

    /// The interface's MAC, which is what the clock identity is built from.
    virtual const std::array<uint8_t, 6>& mac() const = 0;

    /// True when the NIC is doing the stamping. False means the timestamps
    /// come from the kernel, and everything that reads them should say so.
    virtual bool hardwareTimestamps() const = 0;

    /// Whether the interface is up and has a carrier.
    virtual bool linkUp() const = 0;

    /// Joins the PTP group and asks for the timestamps, both once more. For
    /// when the link comes back: a switch forgets who was in the group when a
    /// cable is pulled out, and a driver may forget the timestamps.
    virtual bool rejoin(std::string& error) = 0;

    /// Sends to the PTP group on port 319. When it left comes back later,
    /// through transmitTimestamp().
    virtual bool sendEvent(const uint8_t* data, size_t length, std::string& error) = 0;

    /// When a Sync left, if the stamp of one is waiting, and which Sync.
    virtual bool transmitTimestamp(uint16_t& sequenceId, uint64_t& transmitTimeNs) = 0;

    /// Sends to the group on port 320. General messages carry their time
    /// inside them, so there is nothing to stamp.
    virtual bool sendGeneral(const uint8_t* data, size_t length, std::string& error) = 0;

    /// One datagram, if one is waiting. `receiveTimeNs` is when it arrived,
    /// by the clock that stamps, or zero when that clock did not say.
    virtual bool receive(Channel channel, uint8_t* buffer, size_t capacity, size_t& length,
                         uint64_t& receiveTimeNs) = 0;
};

}  // namespace AES67::LinuxPtpd
