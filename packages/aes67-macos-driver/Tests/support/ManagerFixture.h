//
// ManagerFixture.h
// AES67 macOS Driver - test support
// A StreamManager with nothing started, for the suites that ask it questions.
//
#pragma once

#include "NetworkEngine/StreamManager.h"

#include <array>
#include <cstddef>
#include <utility>

namespace AES67::TestSupport {

// The ring buffers have no default constructor, so the array is built the
// way AES67Device builds its own: one sized buffer per index.
template<size_t... Is>
auto makeRingBufferArray(size_t bufferSize, std::index_sequence<Is...>) {
    return std::array<SPSCRingBuffer<float>, sizeof...(Is)>{
        ((void)Is, SPSCRingBuffer<float>(bufferSize))...
    };
}

/// A manager with nothing started: canAddStream() reads state and opens
/// nothing, and the ring buffers behind it are only ever sized here.
struct ManagerFixture {
    // Initialised from the prvalue, since the buffers hold atomics and the
    // array can be neither moved nor copied once it exists.
    StreamManager::DeviceChannelBuffers in = makeRingBufferArray(64, std::make_index_sequence<128>{});
    StreamManager::DeviceChannelBuffers out = makeRingBufferArray(64, std::make_index_sequence<128>{});
    StreamManager manager{in, out};
};

} // namespace AES67::TestSupport
