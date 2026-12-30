//
// PTPSlaveSockets.h
// AES67 macOS Driver
//
// PTPSlave's two multicast sockets: event (319) and general (320). Opens them
// on the configured interface, sends to the PTP groups and hands over what
// arrives, with the time it arrived. Knows nothing of what the messages say.
//
// open() and close() with no other thread in here; send() and receive() may run
// at the same time.
//
#pragma once

#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <iosfwd>

namespace AES67 {

class PTPSlaveSockets {
public:
    enum class Channel { Event, General };
    enum class Group {
        Primary,    ///< 224.0.1.129, everything but peer delay
        PeerDelay,  ///< 224.0.0.107
    };
    enum class Wait {
        Done,         ///< what had arrived is handed over, or nothing did in time
        Interrupted,  ///< by a signal; wait again
        Failed,       ///< nothing more will arrive
    };
    /// `receiveTimeNs` is 0 for what arrives on the general socket.
    using Handler = std::function<void(const uint8_t* data, size_t len, uint64_t receiveTimeNs,
                                       bool onEventSocket)>;

    PTPSlaveSockets() = default;
    ~PTPSlaveSockets() { close(); }
    PTPSlaveSockets(const PTPSlaveSockets&) = delete;
    PTPSlaveSockets& operator=(const PTPSlaveSockets&) = delete;

    /// Says what went wrong to `errorsOut`, and leaves both closed then.
    bool open(const PTPSlaveConfig& config, std::ostream& errorsOut);
    void close();
    bool isOpen(Channel channel) const { return socketOf(channel) >= 0; }

    /// To the group's port of that channel. False with the reason in errno.
    bool send(Channel channel, Group group, const uint8_t* data, size_t len) const;

    /// Waits up to 250 ms. Messages shorter than a header are dropped here.
    Wait receive(const Handler& handler) const;

    /// CLOCK_REALTIME, the clock of the receive times.
    static uint64_t systemTimeNs();

private:
    int socketOf(Channel channel) const {
        return channel == Channel::Event ? eventSocket_ : generalSocket_;
    }

    int eventSocket_{-1};
    int generalSocket_{-1};
    uint16_t eventPort_{0};
    uint16_t generalPort_{0};
};

}  // namespace AES67
