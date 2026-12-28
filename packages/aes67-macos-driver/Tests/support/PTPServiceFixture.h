//
// PTPServiceFixture.h
// AES67 macOS Driver - test support
// The two ends of the PTP daemon's status socket, for the suites that need one:
// a path of their own, a daemon of the version before, and a wait.
//
#pragma once

#include "doctest.h"

#include "NetworkEngine/PTP/PTPService.h"

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <utility>

namespace AES67::TestSupport {

inline std::string TempSocketPath(const char* name) {
    return std::string("/tmp/aes67ptpd-test-") + name + "-"
           + std::to_string(::getpid()) + ".sock";
}

template <typename Predicate>
bool waitFor(Predicate&& done, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

/// The daemon of the version before, which goes on running when the driver is
/// updated: its status is 68 octets long and says version 1.
class OldDaemon {
public:
    explicit OldDaemon(std::string path) : path_(std::move(path)) {
        ::unlink(path_.c_str());
        listenFd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
        REQUIRE(listenFd_ >= 0);
        sockaddr_un address{};
        address.sun_family = AF_UNIX;
        std::snprintf(address.sun_path, sizeof(address.sun_path), "%s", path_.c_str());
        REQUIRE(::bind(listenFd_, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0);
        REQUIRE(::listen(listenFd_, 4) == 0);
        thread_ = std::thread([this] { serve(); });
    }
    ~OldDaemon() {
        done_ = true;
        thread_.join();
        ::close(listenFd_);
        ::unlink(path_.c_str());
    }

private:
    void serve() {
        std::array<uint8_t, 68> status{};
        const std::array<uint32_t, 3> header{kPTPServiceMagic, 1, status.size()};
        std::memcpy(status.data(), header.data(), sizeof(header));
        status[16] = 1;  // locked
        while (!done_) {
            pollfd waiting{listenFd_, POLLIN, 0};
            if (::poll(&waiting, 1, 20) != 1) continue;
            const int reader = ::accept(listenFd_, nullptr, nullptr);
            if (reader < 0) continue;
            // Two in one go: a reader of a longer one waits for the second.
            std::array<uint8_t, 2 * 68> both{};
            std::copy(status.begin(), status.end(), both.begin());
            std::copy(status.begin(), status.end(), both.begin() + status.size());
            (void)::write(reader, both.data(), both.size());
            // Until it hangs up, which is what refusing it looks like.
            pollfd leaving{reader, POLLIN, 0};
            while (!done_ && ::poll(&leaving, 1, 20) == 0) {}
            ::close(reader);
        }
    }

    std::string path_;
    int listenFd_{-1};
    std::atomic<bool> done_{false};
    std::thread thread_;
};

inline int occurrences(const std::string& text, const std::string& what) {
    int found = 0;
    for (size_t at = text.find(what); at != std::string::npos; at = text.find(what, at + 1)) ++found;
    return found;
}

} // namespace AES67::TestSupport
