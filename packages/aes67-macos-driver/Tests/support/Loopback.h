//
// Loopback.h
// AES67 macOS Driver - Tests
// The loopback interface, by the name this system gives it.
//
// A PTP slave does not start on a named interface that has no address, and the
// portable suites run on Linux too, where there is no lo0.
//
#pragma once

namespace AES67::TestSupport {

#ifdef __APPLE__
inline constexpr const char* kLoopbackInterface = "lo0";
#else
inline constexpr const char* kLoopbackInterface = "lo";
#endif

} // namespace AES67::TestSupport
