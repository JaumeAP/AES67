#include "ExternalReference.h"

#include "PhcClock.h"
#include "ReferenceMath.h"

#include <linux/ptp_clock.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/timex.h>
#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace AES67::LinuxPtpd {
namespace {

/// clock_adjtime carries frequency as parts per million scaled by 2^16, and
/// the servo works in nanoseconds per second, which is parts per billion.
constexpr double kFieldPerNsps = 65536.0 / 1000.0;

}  // namespace

bool ExternalReference::enable(PhcClock& clock, unsigned int channel, unsigned int pin,
                               std::string& error) {
    if (!clock.isHardware()) {
        error = "no PTP hardware clock to stamp the reference against";
        return false;
    }

    clock_ = &clock;
    channel_ = channel;

    struct ptp_clock_caps caps {};
    if (::ioctl(clock.descriptor(), PTP_CLOCK_GETCAPS, &caps) != 0) {
        error = std::string("PTP_CLOCK_GETCAPS: ") + std::strerror(errno);
        return false;
    }
    if (caps.n_ext_ts == 0) {
        error = clock.devicePath() +
                " has no external timestamp channel: this NIC stamps packets but "
                "cannot stamp an input, so the reference cannot be measured "
                "against the clock that stamps";
        return false;
    }
    if (channel >= static_cast<unsigned int>(caps.n_ext_ts)) {
        error = clock.devicePath() + " has " + std::to_string(caps.n_ext_ts) +
                " external timestamp channels; asked for index " +
                std::to_string(channel);
        return false;
    }

    if (caps.n_pins > 0 && !assignPin(pin, caps.n_pins, error)) return false;
    return mayBeArmed_ || request(error);
}

/// A clock with pins stamps nothing until one has been given the function: the
/// CM5's answers EBUSY to a request for timestamps before that.
bool ExternalReference::assignPin(unsigned int pin, int pinCount, std::string& error) {
    if (pin >= static_cast<unsigned int>(pinCount)) {
        error = clock_->devicePath() + " has " + std::to_string(pinCount) +
                " pins; asked for index " + std::to_string(pin);
        return false;
    }

    struct ptp_pin_desc description {};
    description.index = pin;
    if (::ioctl(clock_->descriptor(), PTP_PIN_GETFUNC, &description) == 0 &&
        description.func == PTP_PF_EXTTS && description.chan == channel_) {
        mayBeArmed_ = true;
        return true;
    }

    description = {};
    description.index = pin;
    description.func = PTP_PF_EXTTS;
    description.chan = channel_;
    if (::ioctl(clock_->descriptor(), PTP_PIN_SETFUNC, &description) != 0) {
        error = "PTP_PIN_SETFUNC, pin " + std::to_string(pin) + " of " + clock_->devicePath() +
                ": " + std::strerror(errno);
        return false;
    }
    return true;
}

bool ExternalReference::request(std::string& error) {
    struct ptp_extts_request request {};
    request.index = channel_;
    request.flags = PTP_ENABLE_FEATURE | PTP_RISING_EDGE;
    if (::ioctl(clock_->descriptor(), PTP_EXTTS_REQUEST2, &request) != 0) {
        error = std::string("PTP_EXTTS_REQUEST2: ") + std::strerror(errno);
        return false;
    }
    return true;
}

void ExternalReference::arm() {
    std::string error;
    if (!request(error)) std::fprintf(stderr, "[ptpd] %s\n", error.c_str());
}

double ExternalReference::currentFrequency() const {
    struct timex adjustment {};
    if (::clock_adjtime(clock_->clockId(), &adjustment) < 0) return 0;
    return static_cast<double>(adjustment.freq) / kFieldPerNsps;
}

bool ExternalReference::nextEdge(uint64_t& edgeNs) {
    struct pollfd waiting {};
    waiting.fd = clock_->descriptor();
    waiting.events = POLLIN;
    while (::poll(&waiting, 1, 0) > 0) {
        struct ptp_extts_event event {};
        if (::read(clock_->descriptor(), &event, sizeof(event)) !=
            static_cast<ssize_t>(sizeof(event))) {
            return false;
        }
        if (event.index != channel_) continue;
        edgeNs = static_cast<uint64_t>(event.t.sec) *
                     static_cast<uint64_t>(kNanosecondsPerSecond) +
                 static_cast<uint64_t>(event.t.nsec);
        return true;
    }
    return false;
}

bool ExternalReference::stepClock(int64_t ns) {
    struct timex adjustment {};
    adjustment.modes = ADJ_SETOFFSET | ADJ_NANO;
    adjustment.time.tv_sec = ns / kNanosecondsPerSecond;
    adjustment.time.tv_usec = static_cast<long>(ns % kNanosecondsPerSecond);
    if (adjustment.time.tv_usec < 0) {
        adjustment.time.tv_sec -= 1;
        adjustment.time.tv_usec += kNanosecondsPerSecond;
    }
    if (::clock_adjtime(clock_->clockId(), &adjustment) < 0) {
        std::fprintf(stderr, "[ptpd] stepping the PHC: %s\n", std::strerror(errno));
        return false;
    }
    return true;
}

bool ExternalReference::setFrequency(double nsPerSecond) {
    struct timex adjustment {};
    adjustment.modes = ADJ_FREQUENCY;
    adjustment.freq = std::lround(nsPerSecond * kFieldPerNsps);
    if (::clock_adjtime(clock_->clockId(), &adjustment) < 0) {
        std::fprintf(stderr, "[ptpd] steering the PHC: %s\n", std::strerror(errno));
        return false;
    }
    return true;
}

}  // namespace AES67::LinuxPtpd
