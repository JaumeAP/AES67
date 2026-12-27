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

#include <netinet/in.h>
#include <sys/socket.h>

#include <cstdlib>
#include <string>

using namespace AES67::LinuxPtpd;

TEST_CASE("The daemon hears the groups it joined and no others") {
    // Linux gives a socket on a port every group that any program on the host
    // joined there, on whatever interface (ip(7), IP_MULTICAST_ALL): a daemon
    // on one network would run its election against the masters of another.
    const char* named = std::getenv("AES67_TEST_INTERFACE");
    PtpSockets sockets;
    std::string error;
    const bool open =
        sockets.open(named != nullptr && *named != '\0' ? named : "lo", true, error);
    INFO(error);
    REQUIRE(open);
    for (const int fd : {sockets.eventFd(), sockets.generalFd()}) {
        int all = -1;
        socklen_t length = sizeof(all);
        REQUIRE(::getsockopt(fd, IPPROTO_IP, IP_MULTICAST_ALL, &all, &length) == 0);
        CHECK(all == 0);
    }
}
