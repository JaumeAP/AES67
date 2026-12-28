#include "PhcClock.h"

#include <linux/ethtool.h>
#include <linux/sockios.h>
#include <net/if.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <ctime>

namespace AES67::LinuxPtpd {
namespace {

/// The kernel's mapping from a /dev/ptpN descriptor to a clockid_t, as
/// clock_gettime takes it. It is not a header constant: the ABI is defined as
/// this arithmetic (see the kernel's tools/testing/selftests/ptp).
clockid_t clockIdFor(int fd) {
    return static_cast<clockid_t>((~static_cast<unsigned int>(fd) << 3) | 3);
}

/// ethtool's SIOCETHTOOL/ETHTOOL_GET_TS_INFO says which PHC index an
/// interface's timestamps come from. -1 means the driver offers none.
int phcIndexFor(const std::string& interfaceName, std::string& error) {
    const int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) {
        error = std::string("socket() for ethtool: ") + std::strerror(errno);
        return -1;
    }

    struct ethtool_ts_info info {};
    info.cmd = ETHTOOL_GET_TS_INFO;

    struct ifreq request {};
    std::strncpy(request.ifr_name, interfaceName.c_str(), IFNAMSIZ - 1);
    request.ifr_data = reinterpret_cast<char*>(&info);

    const int result = ::ioctl(sock, SIOCETHTOOL, &request);
    const int savedErrno = errno;
    ::close(sock);

    if (result < 0) {
        error = "ETHTOOL_GET_TS_INFO on " + interfaceName + ": " +
                std::strerror(savedErrno);
        return -1;
    }
    if (info.phc_index < 0) {
        // The clock in a PHY is attached when the interface is brought up.
        error = interfaceName + " reports no PTP hardware clock (is the interface up?)";
        return -1;
    }
    return info.phc_index;
}

}  // namespace

PhcClock::~PhcClock() { close(); }

void PhcClock::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    devicePath_.clear();
}

bool PhcClock::open(const std::string& interfaceName, const std::string& device,
                    std::string& error) {
    const int index = phcIndexFor(interfaceName, error);
    if (index < 0) return false;
    const std::string stampingPath = "/dev/ptp" + std::to_string(index);
    const std::string path = device.empty() ? stampingPath : device;

    const int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        error = "open " + path + ": " + std::strerror(errno);
        return false;
    }

    // By number and not by name: /dev/ptp-something may be a link. The minor
    // of a PTP clock is its index.
    struct stat found {};
    if (::fstat(fd, &found) != 0 || !S_ISCHR(found.st_mode) ||
        ::minor(found.st_rdev) != static_cast<unsigned int>(index)) {
        error = "the packets of " + interfaceName + " are stamped by " + stampingPath +
                ", not by " + path + " (ethtool --set-hwtimestamp-cfg changes it, "
                "from Linux 6.14 on)";
        ::close(fd);
        return false;
    }

    // Reading it once here rather than at the first Sync: a descriptor that
    // opens but does not tick is a configuration problem, and it should be
    // reported at start-up and not three messages into a stream.
    struct timespec now {};
    if (::clock_gettime(clockIdFor(fd), &now) != 0) {
        error = "clock_gettime on " + path + ": " + std::strerror(errno);
        ::close(fd);
        return false;
    }

    fd_ = fd;
    devicePath_ = path;
    return true;
}

clockid_t PhcClock::clockId() const {
    return fd_ >= 0 ? clockIdFor(fd_) : CLOCK_REALTIME;
}

uint64_t PhcClock::currentTimeNs() const {
    struct timespec now {};
    if (::clock_gettime(clockId(), &now) != 0) return 0;
    return static_cast<uint64_t>(now.tv_sec) * 1000000000ULL +
           static_cast<uint64_t>(now.tv_nsec);
}

std::string PhcClock::name() const {
    if (fd_ >= 0) return "PHC " + devicePath_;
    return "CLOCK_REALTIME (no hardware clock)";
}

void PhcClock::setAnnouncedQuality(uint8_t clockClass, PTPClockAccuracy accuracy) {
    clockClass_ = clockClass;
    accuracy_ = accuracy;
}

}  // namespace AES67::LinuxPtpd
