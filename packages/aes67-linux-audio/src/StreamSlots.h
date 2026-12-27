//
// StreamSlots.h
// AES67 Linux audio
//
// The streams the audio thread works on, which the control thread adds to and
// takes from while it runs. The audio thread never waits; the control thread
// does, on taking one out, until the audio thread cannot be using it any more.
//
#pragma once

#include "NetworkEngine/StreamChannelMapper.h"

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <thread>

namespace AES67::LinuxAudio {

template <typename Stream>
class StreamSlots {
public:
    /// One stream on each channel of a card.
    static constexpr size_t kMost = StreamChannelMapper::kMaxDeviceChannels;

    /// False when all are taken.
    bool add(Stream* stream) {
        for (auto& slot : slots_) {
            if (slot.load() == nullptr) {
                slot.store(stream);
                return true;
            }
        }
        return false;
    }

    /// When this returns, `stream` may be destroyed.
    void remove(Stream* stream) {
        for (auto& slot : slots_) {
            if (slot.load() == stream) slot.store(nullptr);
        }
        // Odd while the audio thread is among the streams. One that goes in
        // from now on finds the slot empty, because all of this is in one
        // order for both threads (sequentially consistent, the default).
        const uint64_t seen = passes_.load();
        if (seen % 2 == 0) return;
        while (passes_.load() == seen) std::this_thread::sleep_for(std::chrono::microseconds(200));
    }

    /// The control thread's look at them, or anybody's while no audio runs.
    template <typename Work>
    void forEach(Work&& work) {
        for (auto& slot : slots_) {
            if (Stream* stream = slot.load()) work(*stream);
        }
    }

    /// The audio thread's.
    template <typename Work>
    void pass(Work&& work) {
        passes_.fetch_add(1);
        forEach(work);
        passes_.fetch_add(1);
    }

private:
    std::array<std::atomic<Stream*>, kMost> slots_{};
    std::atomic<uint64_t> passes_{0};
};

}  // namespace AES67::LinuxAudio
