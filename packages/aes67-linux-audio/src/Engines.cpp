#include "Engines.h"

#include <algorithm>

namespace AES67::LinuxAudio {

void PlaybackEngine::period() {
    const size_t queued = card().waiting();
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
