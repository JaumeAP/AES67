//
// ManagerFixture.h
// AES67 macOS Driver - test support
// A StreamManager with nothing started, for the suites that ask it questions.
//
#pragma once

#include "NetworkEngine/StreamManager.h"
#include "Tests/support/RingBuffers.h"

namespace AES67::TestSupport {

/// A manager with nothing started: canAddStream() reads state and opens
/// nothing, and the ring buffers behind it are only ever sized here.
struct ManagerFixture {
    StreamManager::DeviceChannelBuffers in = makeRings(64);
    StreamManager::DeviceChannelBuffers out = makeRings(64);
    StreamManager manager{in, out};
};

} // namespace AES67::TestSupport
