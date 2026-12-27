//
// RingBuffers.h
// AES67 macOS Driver
//
// The 128 device channels a receiver writes to and a transmitter reads from.
//
#pragma once

#include "Shared/RingBuffer.hpp"

#include <array>
#include <cstddef>
#include <utility>

namespace AES67 {

using DeviceRings = std::array<SPSCRingBuffer<float>, 128>;

template<size_t... Is>
DeviceRings makeRings(size_t capacity, std::index_sequence<Is...>) {
    return {((void)Is, SPSCRingBuffer<float>(capacity))...};
}

/// Every channel with this capacity. A ring buffer can be neither copied nor
/// moved: the array is built in the variable or member it initialises.
inline DeviceRings makeRings(size_t capacity) {
    return makeRings(capacity, std::make_index_sequence<std::tuple_size_v<DeviceRings>>{});
}

} // namespace AES67
