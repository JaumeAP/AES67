#include "PtpStreamClock.h"

#include <cstdlib>
#include <ctime>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

constexpr std::chrono::seconds kStartEvery{5};

/// PTPSlave does not lock beyond this.
constexpr int64_t kFarNs = 10'000'000;

std::string farNote(int64_t offsetNs) {
    return "this host's clock is " + std::to_string(offsetNs / 1'000'000) +
           " ms from the grandmaster's, and to lock it has to be within 10: set it to the same "
           "time, or let ptp4l and phc2sys discipline it and use \"clock\": \"system\"";
}

}  // namespace

int64_t systemNanoseconds() {
    timespec now{};
    (void)::clock_gettime(CLOCK_REALTIME, &now);
    return static_cast<int64_t>(now.tv_sec) * 1'000'000'000 + now.tv_nsec;
}

std::string asRefclkIdentity(std::string identity) {
    for (char& c : identity) {
        if (c == ':') c = '-';
        if (c >= 'a' && c <= 'f') c = static_cast<char>(c - 'a' + 'A');
    }
    return identity;
}

PtpStreamClock::PtpStreamClock(PTPSlaveConfig config) : slave_(config) {}

PtpStreamClock::~PtpStreamClock() { slave_.stop(); }

void PtpStreamClock::tick() {
    const auto now = std::chrono::steady_clock::now();
    if (!slave_.isRunning()) {
        if (now < nextStart_) return;
        nextStart_ = now + kStartEvery;
        if (!slave_.start()) {
            status_.note = "cannot listen on the PTP ports, 319 and 320: another PTP program may "
                           "have them, or this one lacks CAP_NET_BIND_SERVICE";
            return;
        }
    }

    const std::string grandmaster = asRefclkIdentity(slave_.getGrandmasterID());
    const int64_t offset = slave_.getOffsetNs();
    if (slave_.isLocked()) {
        status_ = {ClockState::Locked, grandmaster, offset, ""};
        return;
    }
    if (status_.state == ClockState::Locked) status_.state = ClockState::Holdover;
    // In holdover the grandmaster stays the one last followed: it is what the
    // timestamps still count by.
    if (status_.state == ClockState::Unlocked) status_.grandmaster = grandmaster;
    if (grandmaster.empty()) {
        status_.offsetNs.reset();
        status_.note = "no grandmaster heard";
        return;
    }
    status_.offsetNs = offset;
    status_.note = std::llabs(offset) > kFarNs ? farNote(offset) : "following " + grandmaster +
                                                                       ", not locked yet";
}

StreamClock::Reference PtpStreamClock::reference() {
    return [this]() -> std::optional<uint64_t> {
        if (!slave_.isLocked()) return std::nullopt;
        const int64_t offset = slave_.getOffsetNs();
        // Asked again: an offset from after it was lost is no offset.
        if (!slave_.isLocked()) return std::nullopt;
        const int64_t now = systemNanoseconds() - offset;
        if (now < 0) return std::nullopt;
        return static_cast<uint64_t>(now);
    };
}

}  // namespace AES67::LinuxAudio
