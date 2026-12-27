#include "Engines.h"

#include <algorithm>
#include <chrono>
#include <thread>

namespace AES67::LinuxAudio {
namespace {

/// What the card has to have left, besides a period, for waiting to be safe.
constexpr unsigned kSparePerSecond = 500;  // 2 ms

}  // namespace

void PlaybackEngine::period() {
    const size_t queued = card().waiting();
    const CardFormat& format = card().format();
    if (queued > format.period + format.rate / kSparePerSecond) {
        bool wanting = false;
        streams_.pass([&](PlaybackStream& stream) { wanting = stream.wantsMore() || wanting; });
        if (wanting) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return;
        }
    }
    std::fill(interleaved_.begin(), interleaved_.end(), 0.0F);
    streams_.pass([&](PlaybackStream& stream) { stream.render(interleaved_.data(), queued); });
    card().write(interleaved_.data());
}

void CaptureEngine::period() {
    const size_t waiting = card().waiting();
    if (!card().read(interleaved_.data())) return;
    streams_.pass([&](CaptureStream& stream) { stream.take(interleaved_.data(), waiting); });
}

}  // namespace AES67::LinuxAudio
