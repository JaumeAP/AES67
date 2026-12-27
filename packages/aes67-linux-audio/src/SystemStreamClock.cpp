#include "SystemStreamClock.h"

#ifdef __linux__
#include <sys/timex.h>
#endif

#include <utility>

namespace AES67::LinuxAudio {

KernelClock readKernelClock() {
#ifdef __linux__
    timex request{};  // modes 0: only asks
    const int state = ::adjtimex(&request);
    return {state >= 0 && state != TIME_ERROR && (request.status & STA_UNSYNC) == 0, request.tai};
#else
    return {};
#endif
}

SystemStreamClock::SystemStreamClock(const ClockSettings& settings,
                                     std::function<KernelClock()> kernel)
    : settings_(settings), kernel_(std::move(kernel)) {
    status_.grandmaster = settings_.grandmaster;
}

void SystemStreamClock::tick() {
    const KernelClock kernel = kernel_();
    const int seconds = kernel.taiOffset != 0 ? kernel.taiOffset : settings_.taiOffset;
    taiOffsetNs_.store(static_cast<int64_t>(seconds) * 1'000'000'000);
    locked_.store(kernel.synchronised);

    status_.note = "TAI is taken to be " + std::to_string(seconds) + " s ahead of UTC, " +
                   (kernel.taiOffset != 0 ? "as the kernel says" : "from the configuration");
    if (kernel.synchronised) {
        status_.state = ClockState::Locked;
        return;
    }
    if (status_.state == ClockState::Locked) status_.state = ClockState::Holdover;
    status_.note = "nothing disciplines the system clock (STA_UNSYNC); " + status_.note;
}

StreamClock::Reference SystemStreamClock::reference() {
    return [this]() -> std::optional<uint64_t> {
        if (!locked_.load()) return std::nullopt;
        return static_cast<uint64_t>(systemNanoseconds() + taiOffsetNs_.load());
    };
}

}  // namespace AES67::LinuxAudio
