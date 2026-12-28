//
// WaitFor.h
// AES67 core - test support
// Waits for what another thread does, for no longer than it has to.
//
#pragma once

#include <chrono>
#include <thread>

namespace AES67::TestSupport {

template <typename Predicate>
bool waitFor(Predicate&& done, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

} // namespace AES67::TestSupport
