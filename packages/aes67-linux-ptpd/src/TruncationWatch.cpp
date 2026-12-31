#include "TruncationWatch.h"

#include <fstream>
#include <sstream>
#include <utility>

namespace AES67::LinuxPtpd {

TruncationWatch::TruncationWatch(std::string path) : path_(std::move(path)) {
    if (read(atStart_)) last_ = atStart_;
}

uint64_t TruncationWatch::count() {
    uint64_t value = 0;
    if (read(value) && value >= last_) last_ = value;
    return last_ - atStart_;
}

bool TruncationWatch::poll(std::chrono::steady_clock::time_point now) {
    if (now < nextPoll_) return false;
    nextPoll_ = now + std::chrono::seconds(1);
    const uint64_t before = std::exchange(polled_, count());
    return before == 0 && polled_ != 0;
}

/// Two lines for each protocol, both starting with its name: what the counters
/// are called and what they are at, in the same order.
bool TruncationWatch::read(uint64_t& value) const {
    std::ifstream file(path_);
    std::string names;
    std::string values;
    while (std::getline(file, names) && std::getline(file, values)) {
        if (names.rfind("IpExt:", 0) != 0) continue;
        std::istringstream name(names);
        std::istringstream number(values);
        std::string word;
        std::string text;
        while (name >> word && number >> text) {
            if (word == "InTruncatedPkts") {
                std::istringstream parsed(text);
                return static_cast<bool>(parsed >> value);
            }
        }
    }
    return false;
}

}  // namespace AES67::LinuxPtpd
