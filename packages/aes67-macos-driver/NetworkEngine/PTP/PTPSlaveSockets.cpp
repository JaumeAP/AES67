//
// PTPSlaveSockets.cpp
// AES67 macOS Driver
//
#include "PTPSlaveSockets.h"
#include "NetworkEngine/NetworkUtils.h"
#include "NetworkEngine/OwnMulticastOnly.h"
#include "NetworkEngine/SelectWait.h"

#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <ifaddrs.h>
#include <unistd.h>
#include <cerrno>
#include <cstring>
#include <ctime>
#include <iostream>

namespace AES67 {

namespace {
    // PTP multicast addresses (IEEE 1588-2008 Section 13.1). The ports come
    // from PTPSlaveConfig.
    constexpr const char* kPTPPrimaryMulticast = "224.0.1.129";   // Default domain
    // Peer delay uses its own group: 224.0.0.107, link-local by design so a
    // Pdelay exchange never crosses a bridge (IEEE 1588-2008 Annex D.3).
    constexpr const char* kPTPPeerDelayMulticast = "224.0.0.107";

    // PTP header size (IEEE 1588-2008 Section 13.3)
    constexpr size_t kPTPHeaderSize = 34;

    // Max receive buffer
    constexpr size_t kMaxPTPMessageSize = 1500;
}

bool PTPSlaveSockets::open(const PTPSlaveConfig& config, std::ostream& errorsOut) {
    eventPort_ = config.eventPort;
    generalPort_ = config.generalPort;

    // --- Event socket (port 319) ---
    eventSocket_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (eventSocket_ < 0) {
        errorsOut << "[PTPSlave] Failed to create event socket: "
                  << strerror(errno) << '\n';
        return false;
    }

    // Allow address reuse (multiple PTP instances or coexistence with other PTP software)
    int reuse = 1;
    setsockopt(eventSocket_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    setsockopt(eventSocket_, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));

    // Enable SO_TIMESTAMP for kernel-level receive timestamps
    int timestampOn = 1;
    setsockopt(eventSocket_, SOL_SOCKET, SO_TIMESTAMP, &timestampOn, sizeof(timestampOn));

    // Set receive timeout to allow the caller to stop its loop
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 250000; // 250ms
    setsockopt(eventSocket_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    // Bind to event port
    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(config.eventPort);

    if (bind(eventSocket_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
        errorsOut << "[PTPSlave] Failed to bind event socket to port "
                  << config.eventPort << ": " << strerror(errno) << '\n';
        close();
        return false;
    }

    // Join PTP multicast group on our interface
    hearOwnMulticastOnly(eventSocket_);
    struct ip_mreq mreq;
    std::memset(&mreq, 0, sizeof(mreq));
    mreq.imr_multiaddr.s_addr = inet_addr(kPTPPrimaryMulticast);

    // Get interface IP address for the multicast join
    bool addressed = false;
    struct ifaddrs* ifaddrs_ptr = nullptr;
    if (getifaddrs(&ifaddrs_ptr) == 0) {
        for (struct ifaddrs* ifa = ifaddrs_ptr; ifa != nullptr; ifa = ifa->ifa_next) {
            if (ifa->ifa_addr == nullptr) continue;
            if (ifa->ifa_addr->sa_family == AF_INET &&
                config.interfaceName == ifa->ifa_name) {
                mreq.imr_interface = reinterpret_cast<struct sockaddr_in*>(ifa->ifa_addr)->sin_addr;
                addressed = true;
                break;
            }
        }
        freeifaddrs(ifaddrs_ptr);
    }
    // Joined on the system's default interface instead, the start would
    // succeed and nothing would try again when the address comes.
    if (!addressed) {
        errorsOut << "[PTPSlave] "
                  << (config.interfaceName.empty() ? "no interface" : config.interfaceName)
                  << " has no IPv4 address" << (config.interfaceName.empty() ? " to use" : "")
                  << '\n';
        close();
        return false;
    }

    if (setsockopt(eventSocket_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
        errorsOut << "[PTPSlave] Failed to join multicast " << kPTPPrimaryMulticast
                  << " on event socket: " << strerror(errno) << '\n';
        close();
        return false;
    }

    // Peer delay lives on its own group; joined only when it is the
    // configured mechanism, so an end-to-end setup sees no change.
    if (config.delayMechanism == DelayMechanism::PeerToPeer) {
        struct ip_mreq peerMreq = mreq;
        peerMreq.imr_multiaddr.s_addr = inet_addr(kPTPPeerDelayMulticast);
        if (setsockopt(eventSocket_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &peerMreq,
                       sizeof(peerMreq)) < 0) {
            errorsOut << "[PTPSlave] Failed to join multicast "
                      << kPTPPeerDelayMulticast << " on event socket: "
                      << strerror(errno) << '\n';
            close();
            return false;
        }
    }

    // Set outgoing multicast interface
    setsockopt(eventSocket_, IPPROTO_IP, IP_MULTICAST_IF,
               &mreq.imr_interface, sizeof(mreq.imr_interface));

    // Set multicast TTL
    uint8_t ttl = 128;
    setsockopt(eventSocket_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));

    // Multicast loopback: off unless the config asks for it (see
    // PTPSlaveConfig::multicastLoopback for why the test needs it on).
    uint8_t loop = config.multicastLoopback ? 1 : 0;
    setsockopt(eventSocket_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    // The queue this port's PTP travels in. Unmarked by default, which is
    // what it has always sent; a marked segment needs to be told.
    if (config.dscp >= 0) {
        NetworkUtils::setQoSTrafficClass(eventSocket_, config.dscp);
    }

    // --- General socket (port 320) ---
    generalSocket_ = socket(AF_INET, SOCK_DGRAM, 0);
    if (generalSocket_ < 0) {
        errorsOut << "[PTPSlave] Failed to create general socket: "
                  << strerror(errno) << '\n';
        close();
        return false;
    }

    setsockopt(generalSocket_, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
    setsockopt(generalSocket_, SOL_SOCKET, SO_REUSEPORT, &reuse, sizeof(reuse));

    // Receive timeout for general socket
    setsockopt(generalSocket_, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (config.dscp >= 0) {
        NetworkUtils::setQoSTrafficClass(generalSocket_, config.dscp);
    }

    // Bind to general port
    struct sockaddr_in gaddr;
    std::memset(&gaddr, 0, sizeof(gaddr));
    gaddr.sin_family = AF_INET;
    gaddr.sin_addr.s_addr = htonl(INADDR_ANY);
    gaddr.sin_port = htons(config.generalPort);

    if (bind(generalSocket_, reinterpret_cast<struct sockaddr*>(&gaddr), sizeof(gaddr)) < 0) {
        errorsOut << "[PTPSlave] Failed to bind general socket to port "
                  << config.generalPort << ": " << strerror(errno) << '\n';
        close();
        return false;
    }

    // Join multicast on general socket too
    hearOwnMulticastOnly(generalSocket_);
    if (setsockopt(generalSocket_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) < 0) {
        errorsOut << "[PTPSlave] Failed to join multicast " << kPTPPrimaryMulticast
                  << " on general socket: " << strerror(errno) << '\n';
        close();
        return false;
    }

    // Pdelay_Resp_Follow_Up is a general message, so the peer group has to be
    // joined on this socket as well.
    if (config.delayMechanism == DelayMechanism::PeerToPeer) {
        struct ip_mreq peerMreq = mreq;
        peerMreq.imr_multiaddr.s_addr = inet_addr(kPTPPeerDelayMulticast);
        if (setsockopt(generalSocket_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &peerMreq,
                       sizeof(peerMreq)) < 0) {
            errorsOut << "[PTPSlave] Failed to join multicast "
                      << kPTPPeerDelayMulticast << " on general socket: "
                      << strerror(errno) << '\n';
            close();
            return false;
        }
    }

    // The general socket was receive-only until peer delay gave it something
    // to send (Pdelay_Resp_Follow_Up), and a socket with no outgoing
    // multicast interface answers "No route to host".
    setsockopt(generalSocket_, IPPROTO_IP, IP_MULTICAST_IF,
               &mreq.imr_interface, sizeof(mreq.imr_interface));
    setsockopt(generalSocket_, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    setsockopt(generalSocket_, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop));

    std::cout << "[PTPSlave] Sockets created: event=" << config.eventPort
              << " general=" << config.generalPort
              << " multicast=" << kPTPPrimaryMulticast << '\n';

    return true;
}

void PTPSlaveSockets::close() {
    if (eventSocket_ >= 0) {
        ::close(eventSocket_);
        eventSocket_ = -1;
    }
    if (generalSocket_ >= 0) {
        ::close(generalSocket_);
        generalSocket_ = -1;
    }
}

bool PTPSlaveSockets::send(Channel channel, Group group, const uint8_t* data, size_t len) const {
    struct sockaddr_in dest;
    std::memset(&dest, 0, sizeof(dest));
    dest.sin_family = AF_INET;
    dest.sin_addr.s_addr =
        inet_addr(group == Group::Primary ? kPTPPrimaryMulticast : kPTPPeerDelayMulticast);
    dest.sin_port = htons(channel == Channel::Event ? eventPort_ : generalPort_);
    return sendto(socketOf(channel), data, len, 0, reinterpret_cast<struct sockaddr*>(&dest),
                  sizeof(dest)) >= 0;
}

PTPSlaveSockets::Wait PTPSlaveSockets::receive(const Handler& handler) const {
    uint8_t buf[kMaxPTPMessageSize];

    if (eventSocket_ < 0 && generalSocket_ < 0) return Wait::Failed;

    // poll() and not select(): inside coreaudiod a socket may get a number that
    // an fd_set cannot hold. A negative descriptor is passed over.
    struct pollfd sockets[] = {{eventSocket_, POLLIN, 0}, {generalSocket_, POLLIN, 0}};
    const SelectOutcome outcome = waitReadable(sockets, 2, 250);
    if (outcome == SelectOutcome::Interrupted) return Wait::Interrupted;
    if (outcome == SelectOutcome::Failed) return Wait::Failed;
    // Nothing arrived is Done: a segment gone silent is the case the receipt
    // timeout is for (IEEE 1588-2008 sec 9.2.6.11).

    // Check event socket (Sync; Delay_Resp is tolerated here too --
    // it belongs on the general socket per Table 15, and that is
    // where it is really handled since 2026-08-31, but accepting it
    // on 319 costs nothing and covers a master that misplaces it)
    if (sockets[0].revents != 0) {
        // Use recvmsg to get kernel timestamp
        struct msghdr msg;
        struct iovec iov;
        char control[256];

        iov.iov_base = buf;
        iov.iov_len = sizeof(buf);
        msg.msg_name = nullptr;
        msg.msg_namelen = 0;
        msg.msg_iov = &iov;
        msg.msg_iovlen = 1;
        msg.msg_control = control;
        msg.msg_controllen = sizeof(control);
        msg.msg_flags = 0;

        ssize_t n = recvmsg(eventSocket_, &msg, 0);
        if (n >= static_cast<ssize_t>(kPTPHeaderSize)) {
            // Extract kernel receive timestamp if available
            uint64_t receiveTimeNs = systemTimeNs(); // fallback
            struct cmsghdr* cmsg;
            for (cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr;
                 cmsg = CMSG_NXTHDR(&msg, cmsg)) {
                if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SO_TIMESTAMP) {
                    const struct timeval* tvp =
                        reinterpret_cast<const struct timeval*>(CMSG_DATA(cmsg));
                    receiveTimeNs = static_cast<uint64_t>(tvp->tv_sec) * 1000000000ULL +
                                    static_cast<uint64_t>(tvp->tv_usec) * 1000ULL;
                    break;
                }
            }

            handler(buf, static_cast<size_t>(n), receiveTimeNs, true);
        }
    }

    // Check general socket (Follow_Up, Announce)
    if (sockets[1].revents != 0) {
        ssize_t n = recv(generalSocket_, buf, sizeof(buf), 0);
        if (n >= static_cast<ssize_t>(kPTPHeaderSize)) {
            handler(buf, static_cast<size_t>(n), 0, false);
        }
    }

    return Wait::Done;
}

uint64_t PTPSlaveSockets::systemTimeNs() {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
}

}  // namespace AES67
