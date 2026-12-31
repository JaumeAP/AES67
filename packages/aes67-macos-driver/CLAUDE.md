# CLAUDE.md

## Project-specific rules

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

### What this is

A user-space AES67 (AES67-2018) network audio driver for macOS, implemented as a Core Audio `AudioServerPlugIn` using the [libASPL](https://github.com/gavv/libASPL) framework — no kernel extension. Companion pieces: a SwiftUI menu-bar Manager app -- which is also how the driver, the PTP daemon and its LaunchDaemon reach the system, there being no `.pkg` any more -- and CLI test tools for exercising the RTP path over loopback.

**Status matters here.** The RX path is verified with real AES67 hardware; TX, network PTP, and the Manager app are unverified. README.md's "Current Status" / "Known Limitations" sections are the source of truth — don't upgrade a feature's claimed status in docs or comments unless you've actually verified it (real hardware or, at minimum, a passing new test that exercises it).

### Build & test commands

Primary target is macOS (Apple Silicon + x86_64); the CMake config gates driver/Manager-app targets on `APPLE` but tests/tools build cross-platform.

```bash
# Prerequisites (macOS)
brew install cmake
brew tap gavv/gavv && brew install libaspl

# Configure + build everything (driver, tests, tools, examples, Manager app)
mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j

# Run the full test suite
ctest --output-on-failure

# Run a single test suite
ctest -R StreamManager --output-on-failure
# or run the binary directly, e.g.:
./Tests/TestStreamManager

# Doxygen API docs (requires `brew install doxygen`)
make docs

# Install the driver, then reload coreaudiod to pick it up. killall, not
# `launchctl kickstart`: macOS 14.4 made kickstart-ing coreaudiod refuse even
# as root ("Operation not permitted while System Integrity Protection is
# engaged"); coreaudiod is launchd's own, KeepAlive-managed, so killing it is
# enough -- launchd restarts it.
sudo cp -R AES67Driver.driver /Library/Audio/Plug-Ins/HAL/
sudo killall coreaudiod
system_profiler SPAudioDataType | grep -A 5 "AES67"   # verify it loaded
```

Build options (pass as `-DOPTION=OFF` to skip): `BUILD_TESTS`, `BUILD_EXAMPLES`, `BUILD_TOOLS` — all `ON` by default.

**macOS is verified on this machine only; GitHub Actions covers Linux only.** `scripts/gate.sh` runs the configure/build/test steps plus the two lint greps. The workflows in the root `.github/workflows` check what a Mac cannot, and their jobs do not run while the repository is private. `.githooks/pre-push` runs, through the monorepo's `scripts/gate.sh`, the gates of the packages the pushed commits touch and of those built from them (`scripts/gate-select.sh` picks them), so a red build in any of those blocks the push — skip one with `git push --no-verify` or `SKIP_LOCAL_CI=1`. A fresh clone must opt in once with `git config core.hooksPath .githooks`; the setting is local, not carried by the repo, and it points at the root of the monorepo -- it was left pointing at the old standalone checkout by the move, which meant no push was gated at all until 2026-09-05. The gate builds everything in this package: driver, tests, tools and examples (tools and examples were excluded until 2026-09-04, which let them rot unnoticed). The Manager app is `packages/aes67-macos-manager` now, with a gate of its own that the tree gate runs after this one.

**The platform-free core is the sibling package `packages/aes67-core`**, pulled in with `add_subdirectory` and no longer a submodule of anything. Editing it is an ordinary edit in this tree, in the same commit as the change that needs it -- there is no submodule bump any more. Its test suites (`packages/aes67-core/CMakeLists.txt` is the list) build and run from the root `ctest` alongside this package's, and so do those of `packages/aes67-profiles`, the package the compatibility profiles, the Dolby per-model data and the PTP profiles moved to on 2026-09-07 -- tables both this core and the Teensy firmware read, so neither carries a copy; they were forced off here until 2026-09-05, which meant nobody ran them at all. What belongs here is macOS-specific code plus `aes67_net`. The old wording, that this repository was the base others consume, is what the split undid.

**Superseded:** `aes67_core` (platform-free) and `aes67_net` (adds BSD sockets) in `CMakeLists.txt` are the contract; see the README. Nothing reachable from `AES67_CORE_SOURCES` may include an Apple framework or a socket header, transitively — the gate fails on it. When adding a file to the core list, check what its headers pull in, not just the `.cpp`.

Tests carry CTest labels: `unit`, `timing` (wall-clock or multi-threaded), `network` (needs real multicast), `integration`, `interop` (replayed traffic from real gear). The gate runs `ctest -LE timing`, so labelling a new test is what excludes it — never add a name to a regex. Every test has `TIMEOUT 60`, except `PTPLoopback` at 90. Extra modes: `scripts/gate.sh --sanitize` (ASan+UBSan) and `--tsan` (ThreadSanitizer) build in their own tree and run everything except `network`; `scripts/coverage.sh` produces an llvm-cov report from a `-DAES67_COVERAGE=ON` build.

Test suites use doctest (the `external/doctest` submodule at the root of the monorepo, shared with the core; link `doctest_headers`, define `DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN`); the migration off hand-written `main`s finished, so a new suite has no other shape to copy. Never use bare `assert()` in a test: the gate builds Release with `-DNDEBUG` and it compiles away silently.

The Manager app has host tests of its own: `../aes67-macos-manager/run-tests.sh`, registered as the CTest
`ManagerAppUnit` by `packages/aes67-macos-manager`'s own CMakeLists. Plain `swiftc`, no XCTest and
no SwiftPM, covering the parts that are pure values
-- today `Models/PrivilegedScript.swift`, which builds the one privileged command the app runs.
That command crosses AppleScript's escaping and then the shell's, and getting it wrong produces a
script that silently fails to compile rather than an error anyone sees.

The app installs the driver itself (`DriverManager.installDriver`), and registers the PTP daemon
with `SMAppService` from the copy inside its own bundle (`Contents/MacOS/aes67ptpd`, plist in
`Contents/Library/LaunchDaemons`) rather than copying anything into `/Library` or `/usr/local`.
There is no `.pkg`: `make dmg` builds the disk image that is the whole delivery.

Manager app can be built standalone: `cd ../aes67-macos-manager && ./build.sh` (add `--force` to skip its up-to-date check; it does a raw `swiftc` compile, not SwiftPM, though `Package.swift` exists for editor/IDE support).

Most CTest names map 1:1 to `Tests/*.cpp`, and `Tests/CMakeLists.txt` is that list, not this file. Three do not: `ToolArguments` is `Tests/TestToolArguments.cpp` registered from `Tools/CMakeLists.txt`, because it names targets defined there and `Tools/` is configured after `Tests/`, and `InteropSim` and `DanteInteropSim` are the `Tools/*.cpp` programs themselves, run as tests because they check themselves and return non-zero; suites whose subject lives in the core were moved to that repository and run in its gate. `BenchmarkIOHandler` is built but not registered as a CTest — run it directly for RT performance characterisation.

Always build out-of-source in a `build/` directory as shown above. The root-level `Makefile`, `CTestTestfile.cmake` and `CPackConfig.cmake`/`CPackSourceConfig.cmake` — stale artifacts of a prior in-source build, carrying another machine's absolute paths — were deleted on 2026-09-04, along with two arm64 binaries committed under `Examples/`; `.gitignore` now names all of them so an in-source run cannot put them back.

### Architecture

```
Driver/          AudioServerPlugIn (libASPL): device declaration, IO callbacks, SDP parsing
NetworkEngine/   RTP, PTP, stream lifecycle, SAP/RTSP discovery
Shared/          Cross-cutting: what is left that is macOS-specific; the ring buffer, types, config, logging and error recovery are in the core
Tools/           CLI sender/receiver for exercising the RTP path over loopback (no hardware needed)
Tests/           One CMake target + CTest entry per subsystem, plus multi-stream/full-path integration tests
```

#### Data flow and thread boundaries

This is the load-bearing concept in the codebase: **three thread domains connected only through lock-free structures.**

1. **Core Audio IO thread** (real-time, deadline-bound, owned by `coreaudiod`) — runs `AES67IOHandler`, called by libASPL's `Device::onReadClientInput`/`onWriteMixedOutput` per audio cycle.
2. **Network threads** (per-stream RTP receive/transmit loops, owned by `RTPReceiver`/`RTPTransmitter`) — socket recv/send, codec decode/encode, jitter buffer management.
3. **Control thread(s)** (init, Manager app IPC, SAP/RTSP discovery) — owns `StreamManager`, may block, lock, allocate.

The only thing the IO thread is allowed to touch is `NetworkEngine/RTSafeStreamInterface.h`, in the core: a non-owning view over per-channel `SPSCRingBuffer<float>` (one producer, one consumer, `Shared/RingBuffer.hpp`, also in the core) plus atomic counters/flags. It is deliberately banned from holding a reference to `StreamManager` and every method is `noexcept`, lock-free, non-blocking — this is enforced by construction, not convention, so preserve that shape when touching IO-thread code: **never add a mutex, allocation, or `StreamManager` pointer reachable from `AES67IOHandler`.**

`StreamManager` (`NetworkEngine/StreamManager.h`) is the non-RT coordinator: owns all RX/TX stream lifecycles, channel mapping (`StreamChannelMapper`), config persistence (`StreamConfig`), and PTP clock manager. Every public method takes a mutex — it must never be called from the IO thread. `setIOActive(bool)` is the bridge between domains: Core Audio's `StartIO`/`StopIO` toggles it, and `StreamManager` starts/stops the dormant RTP receiver/transmitter threads accordingly (RTP threads have zero idle CPU when no client is running).

Audio channel buffers (`DeviceChannelBuffers = std::array<SPSCRingBuffer<float>, 128>`) are owned by `AES67Device` and referenced by both `RTSafeStreamInterface` (IO thread) and `StreamManager` (network threads write/read the same buffers from their own non-RT side). 128 channels in, 128 out, fixed.

#### PTP has two independent layers — don't conflate them

- **`PTPClock`** (one per PTP domain): production uses `getLockedTime()`, the network's time while there is a lock, which a sender's RTP timestamps are counted from, and `getDiagnostics()`, which says whether there is one. Its media clock recovery (AES67-2018 §8.2), a PLL (`PhaseLockedLoop`) over RTP timestamps, has no caller in production.
- **`PTPSlave`** (network IEEE 1588 slave-only sync): full Sync/Follow_Up/Delay_Req/Delay_Resp exchange on 224.0.1.129:319/320. It moves no clock: it measures the offset, and `PTPDInterface` hands that to `PTPClock`. It locks once eight measurements in a row agree. It has locked to `ptp4l` but **never to a hardware grandmaster**. It needs no root on macOS; while its ports cannot be opened the driver goes on with the local clock and tries again every five seconds.

#### One implementation per job

The jitter-buffer and packet-pool alternatives that used to sit unbuilt in
`NetworkEngine/RTP/` went to `aes67-core` with the rest of the platform-free
code; what is left here is what the build compiles. The active implementations
are `LockFreeCircularJitterBuffer` and `LockFreePacketPool`, both in the core.
Before assuming a change takes effect, check which file the target you are
building actually compiles — `CMakeLists.txt` / `Tests/CMakeLists.txt` source
lists, not file presence.

#### Configuration & persistence

- Stream configs persist as JSON, search order in `StreamConfig.cpp`: `$AES67_CONFIG_PATH` env var → `~/Library/Application Support/AES67Driver/streams.json` → `/Library/Application Support/AES67Driver/streams.json` (system-wide default).
- Network interface (`Config`/`StreamConfig`) accepts an interface name (`"en0"`), a literal IP, or auto-detects if unset — see `NetworkEngine/NetworkInterfaceDetection.cpp`. Multicast joins bind to this interface explicitly (`IP_MULTICAST_IF`) to avoid duplicate packets on multi-NIC machines — preserve that behavior in any RTP socket changes.
- Runtime debug logging for the driver goes to `/tmp/aes67driver_debug.log` via `Driver/DebugLog.h` (`AES67_LOG`/`AES67_LOGF`); `Shared/NonBlockingLogger` is the RT-safe logger for use from audio-adjacent paths.

#### Manager app

SwiftUI app in `packages/aes67-macos-manager`; `Models/DriverManager.swift` wraps `DriverManager.cpp` (a small C++ shim over Core Audio HAL APIs) to talk to the installed driver. Build with its `build.sh` (plain `swiftc`, not SwiftPM, despite `Package.swift` existing). Its functional status against a live driver is unverified — treat UI claims skeptically per README.

### Conventions

- C++20 throughout the native code (`CMAKE_CXX_STANDARD 20`, enforced). Warnings are `-Wall -Wextra -Wpedantic` with unused-parameter and missing-field-initializer silenced; keep new code warning-clean under those flags.
- Everything native lives in the `AES67` namespace.
- Header/impl pairs use `.h`/`.cpp` except the core's `Shared/RingBuffer.hpp` (header-only) and `Shared/Config.hpp`.
- Preserve the RT-safety boundary described above in any change touching `Driver/AES67IOHandler.*` or `NetworkEngine/RTSafeStreamInterface.h` — this is the one architectural invariant the codebase is built around, and it's checked by convention/review, not by a static analyzer.
- When adding new functionality to `NetworkEngine`/`Driver`, add a corresponding CTest target in `Tests/CMakeLists.txt` following the existing per-subsystem pattern (own `add_executable` compiling only the sources it needs, plus `add_test`).
