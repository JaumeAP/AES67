//
// StreamMeter.h
// AES67 Linux audio
//
// What the audio thread leaves about one stream for the status page.
//
#pragma once

#include <atomic>
#include <cstdint>

namespace AES67::LinuxAudio {

struct StreamMeter {
    std::atomic<bool> running{false};    ///< audio goes through
    std::atomic<float> driftPpm{0.0F};   ///< the stream's clock against the card's
    std::atomic<uint32_t> fill{0};       ///< frames in the ring when last looked at
    std::atomic<uint32_t> target{0};     ///< frames there should be, on average
    std::atomic<uint64_t> restarts{0};   ///< times audio was interrupted
};

}  // namespace AES67::LinuxAudio
