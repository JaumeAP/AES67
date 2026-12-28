//
// TestPtpSockets.cpp
// aes67-linux-ptpd - Tests
//
// What the daemon's two sockets are open for. Linux only, and as root: PTP is
// on ports 319 and 320. Over the loopback, or the interface that
// AES67_TEST_INTERFACE names; lo has no MULTICAST flag until somebody gives it
// one, and then this says that it could not open them.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "PtpSockets.h"
#include "PtpWire.h"

#include <linux/net_tstamp.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cstdlib>
#include <string>
#include <vector>

using namespace AES67::LinuxPtpd;

namespace {

std::string interfaceUnderTest() {
    const char* named = std::getenv("AES67_TEST_INTERFACE");
    return named != nullptr && *named != '\0' ? named : "lo";
}

int optionOf(int fd, int level, int option) {
    int value = -1;
    socklen_t length = sizeof(value);
    REQUIRE(::getsockopt(fd, level, option, &value, &length) == 0);
    return value;
}

}  // namespace

TEST_CASE("The daemon hears the groups it joined and no others") {
    // Linux gives a socket on a port every group that any program on the host
    // joined there, on whatever interface (ip(7), IP_MULTICAST_ALL): a daemon
    // on one network would run its election against the masters of another.
    PtpSockets sockets;
    std::string error;
    const bool open = sockets.open(interfaceUnderTest(), error);
    INFO(error);
    REQUIRE(open);
    for (const int fd : {sockets.eventFd(), sockets.generalFd()}) {
        CHECK(optionOf(fd, IPPROTO_IP, IP_MULTICAST_ALL) == 0);
    }
    CHECK(sockets.rejoin(error));
    // And again, whatever is left of the membership.
    CHECK(sockets.rejoin(error));
}

TEST_CASE("Without the NIC's timestamps it has the kernel's, and says so") {
    PtpSockets sockets;
    std::string error;
    CHECK_FALSE(sockets.open("no-such-one", error));
    CHECK(error == "no interface called no-such-one");

    // The loopback has no hardware clock.
    REQUIRE(sockets.open("lo", error));
    CHECK_FALSE(sockets.useHardwareTimestamps(error));
    CHECK(error.find("SIOCSHWTSTAMP") != std::string::npos);
    CHECK_FALSE(sockets.hardwareTimestamps());
    CHECK(optionOf(sockets.eventFd(), SOL_SOCKET, SO_TIMESTAMPING) ==
          (SOF_TIMESTAMPING_RX_SOFTWARE | SOF_TIMESTAMPING_TX_SOFTWARE |
           SOF_TIMESTAMPING_SOFTWARE));
}

TEST_CASE("Empty datagrams do not hide what comes after them") {
    PtpSockets sockets;
    std::string error;
    REQUIRE(sockets.open(interfaceUnderTest(), error));

    const int sender = ::socket(AF_INET, SOCK_DGRAM, 0);
    REQUIRE(sender >= 0);
    struct sockaddr_in here {};
    here.sin_family = AF_INET;
    here.sin_port = htons(kEventPort);
    here.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const std::vector<uint8_t> message(kSyncSize, 0x5A);
    for (const size_t length : {size_t{0}, size_t{0}, size_t{0}, message.size()}) {
        REQUIRE(::sendto(sender, message.data(), length, 0,
                         reinterpret_cast<struct sockaddr*>(&here), sizeof(here)) ==
                static_cast<ssize_t>(length));
    }
    ::close(sender);

    // As Grandmaster reads: until there is no more.
    uint8_t buffer[kMaxMessageSize];
    size_t length = 0;
    uint64_t timeNs = 0;
    std::vector<size_t> lengths;
    while (sockets.receive(PtpTransport::Channel::Event, buffer, sizeof(buffer), length, timeNs)) {
        lengths.push_back(length);
    }
    CHECK(lengths == std::vector<size_t>{0, 0, 0, kSyncSize});
}
