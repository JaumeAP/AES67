#include "PtpSockets.h"

#include "NetworkEngine/OwnMulticastOnly.h"
#include "PtpWire.h"

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <linux/errqueue.h>
#include <linux/if_packet.h>
#include <linux/net_tstamp.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>

namespace AES67::LinuxPtpd {
namespace {

uint64_t toNanoseconds(const struct timespec& ts) {
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(ts.tv_nsec);
}

/// The hardware stamp is ts[2]; ts[0] is the software one. Never one for the
/// other: they are the times of two clocks, and a packet the NIC did not stamp
/// has no time of its clock.
uint64_t timestampFrom(const struct scm_timestamping& stamping, bool hardware) {
    return toNanoseconds(stamping.ts[hardware ? 2 : 0]);
}

}  // namespace

PtpSockets::~PtpSockets() { close(); }

void PtpSockets::close() {
    if (eventFd_ >= 0) ::close(eventFd_);
    if (generalFd_ >= 0) ::close(generalFd_);
    eventFd_ = -1;
    generalFd_ = -1;
}

bool PtpSockets::linkUp() const {
    struct ifreq request {};
    std::strncpy(request.ifr_name, interfaceName_.c_str(), IFNAMSIZ - 1);
    if (::ioctl(generalFd_, SIOCGIFFLAGS, &request) < 0) return false;
    return (request.ifr_flags & IFF_UP) != 0 && (request.ifr_flags & IFF_RUNNING) != 0;
}

bool PtpSockets::rejoin(std::string& error) {
    // The kernel says that this machine is in a group when the first of its
    // sockets joins it on the interface, so both have to have left first. One
    // that was no longer in it cannot leave, which is no failure.
    for (const int fd : {eventFd_, generalFd_}) setMembership(fd, false);
    for (const int fd : {eventFd_, generalFd_}) {
        if (!setMembership(fd, true)) {
            error = std::string("IP_ADD_MEMBERSHIP: ") + std::strerror(errno);
            return false;
        }
    }
    return !hardwareTimestamps_ || enableHardwareTimestamping(error);
}

/// By the index of the interface: its address may change, and a membership
/// that was asked for by address could not be found again.
bool PtpSockets::setMembership(int fd, bool member) const {
    struct ip_mreqn group {};
    ::inet_pton(AF_INET, kPtpPrimaryGroup, &group.imr_multiaddr);
    group.imr_ifindex = static_cast<int>(interfaceIndex_);
    return ::setsockopt(fd, IPPROTO_IP, member ? IP_ADD_MEMBERSHIP : IP_DROP_MEMBERSHIP, &group,
                        sizeof(group)) == 0;
}

bool PtpSockets::enableHardwareTimestamping(std::string& error) const {
    struct hwtstamp_config config {};
    config.tx_type = HWTSTAMP_TX_ON;
    config.rx_filter = HWTSTAMP_FILTER_PTP_V2_EVENT;

    struct ifreq request {};
    std::strncpy(request.ifr_name, interfaceName_.c_str(), IFNAMSIZ - 1);
    request.ifr_data = reinterpret_cast<char*>(&config);

    const int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        error = std::string("socket() for SIOCSHWTSTAMP: ") + std::strerror(errno);
        return false;
    }
    const int result = ::ioctl(sock, SIOCSHWTSTAMP, &request);
    const int savedErrno = errno;
    ::close(sock);

    if (result < 0) {
        error = "SIOCSHWTSTAMP on " + interfaceName_ + ": " +
                std::strerror(savedErrno) +
                (savedErrno == EPERM ? " (needs CAP_NET_ADMIN)" : "");
        return false;
    }
    // The driver writes back what it will really do.
    if (config.tx_type == HWTSTAMP_TX_OFF || config.rx_filter == HWTSTAMP_FILTER_NONE) {
        error = interfaceName_ + " does not stamp PTP events in both directions";
        return false;
    }
    return true;
}

bool PtpSockets::openOne(uint16_t port, int& fd, std::string& error) {
    fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        error = std::string("socket(): ") + std::strerror(errno);
        return false;
    }

    int on = 1;
    if (::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) < 0) {
        error = std::string("SO_REUSEADDR: ") + std::strerror(errno);
        return false;
    }

    struct sockaddr_in address {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons(port);
    if (::bind(fd, reinterpret_cast<struct sockaddr*>(&address), sizeof(address)) < 0) {
        error = "bind " + std::to_string(port) + ": " + std::strerror(errno) +
                (errno == EACCES ? " (ports below 1024 need privilege)" : "");
        return false;
    }

    hearOwnMulticastOnly(fd);
    if (!setMembership(fd, true)) {
        error = std::string("IP_ADD_MEMBERSHIP: ") + std::strerror(errno);
        return false;
    }

    // Send out of the interface we were given, not out of whichever one the
    // routing table prefers for a multicast address. By index and with no
    // address: a socket told one goes on using it after the interface has got
    // another, and the kernel then refuses to send.
    struct ip_mreqn output {};
    output.imr_ifindex = static_cast<int>(interfaceIndex_);
    if (::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &output, sizeof(output)) < 0) {
        error = std::string("IP_MULTICAST_IF: ") + std::strerror(errno);
        return false;
    }

    // IEEE 1588 Annex D: one hop. Nothing is gained by letting PTP leave the
    // subnet, and a stray master two networks away is a fault nobody sees.
    const int ttl = 1;
    if (::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl)) < 0) {
        error = std::string("IP_MULTICAST_TTL: ") + std::strerror(errno);
        return false;
    }

    // Do not hear our own Announce and Sync back: the loop would treat them
    // as a foreign master.
    const int loop = 0;
    if (::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_LOOP, &loop, sizeof(loop)) < 0) {
        error = std::string("IP_MULTICAST_LOOP: ") + std::strerror(errno);
        return false;
    }

    // DSCP 46 (Expedited Forwarding) on the event socket and 34 on the
    // general one, as AES67 sec 6.3 asks for. The field is the top six bits.
    const int dscp = (port == kEventPort ? 46 : 34) << 2;
    if (::setsockopt(fd, IPPROTO_IP, IP_TOS, &dscp, sizeof(dscp)) < 0) {
        error = std::string("IP_TOS: ") + std::strerror(errno);
        return false;
    }

    return true;
}

bool PtpSockets::open(const std::string& interfaceName, std::string& error) {
    close();
    hardwareTimestamps_ = false;
    interfaceName_ = interfaceName;
    interfaceIndex_ = ::if_nametoindex(interfaceName.c_str());
    if (interfaceIndex_ == 0) {
        error = "no interface called " + interfaceName;
        return false;
    }

    // The MAC is what the clock identity is made of, and without an IPv4
    // address nothing can be sent. Both come from the same walk.
    struct ifaddrs* addresses = nullptr;
    if (::getifaddrs(&addresses) != 0) {
        error = std::string("getifaddrs(): ") + std::strerror(errno);
        return false;
    }
    bool haveMac = false;
    bool haveAddress = false;
    for (const struct ifaddrs* entry = addresses; entry != nullptr; entry = entry->ifa_next) {
        if (entry->ifa_addr == nullptr || interfaceName != entry->ifa_name) continue;
        if (entry->ifa_addr->sa_family == AF_PACKET) {
            const auto* link = reinterpret_cast<const struct sockaddr_ll*>(entry->ifa_addr);
            if (link->sll_halen == 6) {
                std::memcpy(mac_.data(), link->sll_addr, 6);
                haveMac = true;
            }
        } else if (entry->ifa_addr->sa_family == AF_INET) {
            haveAddress = true;
        }
    }
    ::freeifaddrs(addresses);

    if (!haveMac) {
        error = interfaceName + " has no MAC address to build a clock identity from";
        return false;
    }
    if (!haveAddress) {
        error = interfaceName + " has no IPv4 address; PTP over UDP needs one";
        return false;
    }

    return openOne(kEventPort, eventFd_, error) && openOne(kGeneralPort, generalFd_, error) &&
           askForTimestamps(SOF_TIMESTAMPING_RX_SOFTWARE | SOF_TIMESTAMPING_TX_SOFTWARE |
                                SOF_TIMESTAMPING_SOFTWARE,
                            error);
}

bool PtpSockets::useHardwareTimestamps(std::string& error) {
    hardwareTimestamps_ =
        enableHardwareTimestamping(error) &&
        askForTimestamps(SOF_TIMESTAMPING_RX_HARDWARE | SOF_TIMESTAMPING_TX_HARDWARE |
                             SOF_TIMESTAMPING_RAW_HARDWARE,
                         error);
    return hardwareTimestamps_;
}

/// For both directions on the event socket. The general socket needs none: its
/// messages carry the time rather than being timed. Without OPT_TSONLY a stamp
/// brings back the packet it is of, which is how a late one is told from the
/// one that is awaited.
bool PtpSockets::askForTimestamps(int flags, std::string& error) const {
    if (::setsockopt(eventFd_, SOL_SOCKET, SO_TIMESTAMPING, &flags, sizeof(flags)) == 0) {
        return true;
    }
    error = std::string("SO_TIMESTAMPING: ") + std::strerror(errno);
    return false;
}

bool PtpSockets::sendTo(int fd, uint16_t port, const uint8_t* data, size_t length,
                        std::string& error) {
    if (fd < 0) {
        error = "the sockets are not open";
        return false;
    }

    struct sockaddr_in destination {};
    destination.sin_family = AF_INET;
    destination.sin_port = htons(port);
    ::inet_pton(AF_INET, kPtpPrimaryGroup, &destination.sin_addr);

    if (::sendto(fd, data, length, 0, reinterpret_cast<struct sockaddr*>(&destination),
                 sizeof(destination)) < 0) {
        error = "sendto(" + std::to_string(port) + "): " + std::strerror(errno);
        return false;
    }
    return true;
}

bool PtpSockets::sendEvent(const uint8_t* data, size_t length, std::string& error) {
    return sendTo(eventFd_, kEventPort, data, length, error);
}

bool PtpSockets::sendGeneral(const uint8_t* data, size_t length, std::string& error) {
    return sendTo(generalFd_, kGeneralPort, data, length, error);
}

bool PtpSockets::transmitTimestamp(uint16_t& sequenceId, uint64_t& transmitTimeNs) {
    uint8_t packet[kMaxMessageSize];
    size_t length = 0;
    while (readMessage(eventFd_, MSG_ERRQUEUE, packet, sizeof(packet), length, transmitTimeNs)) {
        // The packet as it left, whatever headers it went out with. Sync is
        // the only event message this daemon sends, and it is the end of it.
        PTPHeader header{};
        if (transmitTimeNs == 0 || length < kSyncSize ||
            !ptpParseHeader(packet + length - kSyncSize, kSyncSize, header) ||
            header.getMessageType() != PTPMessageType::Sync) {
            continue;
        }
        sequenceId = header.sequenceId;
        return true;
    }
    return false;
}

bool PtpSockets::receive(Channel channel, uint8_t* buffer, size_t capacity, size_t& length,
                         uint64_t& receiveTimeNs) {
    return readMessage(channel == Channel::Event ? eventFd_ : generalFd_, 0, buffer, capacity,
                       length, receiveTimeNs);
}

bool PtpSockets::readMessage(int fd, int flags, uint8_t* buffer, size_t capacity, size_t& length,
                             uint64_t& timeNs) const {
    length = 0;
    timeNs = 0;
    if (fd < 0) return false;

    uint8_t control[512];
    struct iovec vector {};
    vector.iov_base = buffer;
    vector.iov_len = capacity;

    struct msghdr message {};
    message.msg_iov = &vector;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof(control);

    const ssize_t received = ::recvmsg(fd, &message, flags | MSG_DONTWAIT);
    // An empty datagram is one: taken for none, it would leave what is behind
    // it in the queue, and with a full queue the kernel drops the stamps too.
    if (received < 0) return false;
    length = static_cast<size_t>(received);

    for (struct cmsghdr* header = CMSG_FIRSTHDR(&message); header != nullptr;
         header = CMSG_NXTHDR(&message, header)) {
        if (header->cmsg_level == SOL_SOCKET && header->cmsg_type == SO_TIMESTAMPING) {
            struct scm_timestamping stamping {};
            std::memcpy(&stamping, CMSG_DATA(header), sizeof(stamping));
            timeNs = timestampFrom(stamping, hardwareTimestamps_);
        }
    }
    return true;
}

}  // namespace AES67::LinuxPtpd
