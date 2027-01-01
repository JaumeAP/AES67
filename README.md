# AES67

AES67 audio-over-IP: a macOS driver, the platform-free core it is built on,
and a PTP library for the Teensy. The packages are kept together because they
are read together, not because they build together.

## What is here

| Package | What it is | Built with |
|---------|------------|------------|
| [`packages/aes67-profiles`](packages/aes67-profiles) | The tables every implementation here has to agree on: the AoIP compatibility profiles, the Dolby per-model data and the PTP profiles. Freestanding headers -- no platform, no operating system, no other package -- so the macOS core and the Teensy firmware read the same numbers instead of keeping two copies | CMake, C++20 |
| [`packages/aes67-core`](packages/aes67-core) | The platform-free core: SDP parsing, the RTP wire header, the jitter buffer and packet pool, the media-clock PLL, channel mapping, configuration. No Apple framework, no socket header, no operating system — checked, not just intended | CMake, C++20 |
| [`packages/aes67-macos-driver`](packages/aes67-macos-driver) | The macOS AudioServerPlugIn driver, the PTP daemon and the tools | CMake, C++20 and Objective-C++ |
| [`packages/aes67-macos-manager`](packages/aes67-macos-manager) | The SwiftUI manager app: what a person runs, and what installs the driver and the daemon it carries as resources. Built by its own `build.sh` against the driver package's `build/` | swiftc, Swift 5 |
| [`packages/aes67-linux-ptpd`](packages/aes67-linux-ptpd) | A PTP grandmaster for Linux, written for a Raspberry Pi Compute Module 5: it serves the network card's hardware clock, disciplined to a reference pulse, and reads its rates from `aes67-profiles`. Announce, Sync/Follow_Up and Delay_Resp; it gives way to a better master and takes over again, and has no slave side | CMake, C++20 |
| [`packages/aes67-linux-audio`](packages/aes67-linux-audio) | AES67 streams in and out of an ALSA sound card, as a Linux service and without a kernel module: the driver's own network code, with an asynchronous resampler between the network's clock and the card's | CMake, C++20 |
| [`packages/aes67-ravenna`](packages/aes67-ravenna) | RAVENNA's session layer and the NMOS APIs a controller routes with: DNS-SD over mDNS and the RTSP DESCRIBE that hands over the SDP, IS-04 so the device is on the list, IS-05 to give one device another's stream, IS-08 for the grid channel by channel. The SDP is the core's and the grid is the core's matrix | CMake, C++20 |
| [`packages/t41-ptp`](packages/t41-ptp) | IEEE 1588 for the Teensy 4.1, a fork of `IMS-AS-LUH/t41-ptp`, carrying QNEthernet and TimeLib under `libraries/`. A submodule: [`JaumeAP/t41-ptp`](https://github.com/JaumeAP/t41-ptp), the only package here that is a repository of its own | Arduino / PlatformIO |

The grandmaster box is not here: it is a project of its own, and takes this
repository as a dependency at a fixed commit.

## Verification

**Every package verifies itself.** Each has a gate of its own that builds it,
runs its tests and applies whatever checks that package needs — the core has a
platform-freedom contract, the driver has a CMake sanity check, `t41-ptp`
compiles for the board. None of them depends on another package's gate to be
covered.

`scripts/gate.sh` runs the checks of every package, or of the ones named as
arguments, in order and stops at the first failure. It
owns no checks of its own; it knows which packages there are and nothing about
what any of them does.

```bash
scripts/gate.sh                    # the cheap half of every package: seconds
AES67_ANALYSE=1 scripts/gate.sh    # plus clang-tidy, cppcheck, ASan/UBSan, fuzzing and coverage: many minutes
```

The analysis needs clang-tidy and cppcheck, and fails where one is missing.
`scripts/setup-tools.sh` installs both, once per machine.

Each package's gate can be run on its own, from anywhere:

```bash
packages/aes67-profiles/scripts/gate.sh
packages/aes67-core/scripts/gate.sh
packages/aes67-ravenna/scripts/gate.sh
packages/aes67-macos-driver/scripts/gate.sh
packages/aes67-macos-manager/scripts/gate.sh
packages/aes67-linux-ptpd/scripts/gate.sh
packages/aes67-linux-audio/scripts/gate.sh
packages/t41-ptp/scripts/gate.sh
```

Verification is local. Before a push, `.githooks/pre-push` runs the gates of the
packages the pushed commits touch and of those built from them
(`scripts/gate-select.sh` picks them, `scripts/test-gate-select.sh` checks the
choice), and asks about the static analysis when the push is to the default
branch. A change to the build outside `packages/`, or a push it cannot work out,
runs every package, the Linux ones too; documentation alone runs nothing. When
the push selects packages one by one, a Mac leaves the two Linux ones to GitHub
Actions if GitHub confirms that the repository is public. A fresh clone has to opt in once, because hook configuration is local
and does not travel with a repository:

```bash
git config core.hooksPath .githooks
```

No job runs while the repository is private.
`.github/workflows/macos.yml` runs every package's gate on a hosted Mac, with the
static analysis, the sanitizers and the timing and network suites, and loads the
driver into that machine's Core Audio. The other workflows are for what a Mac
push does not check.
`.github/workflows/linux-ptpd.yml` compiles the Linux daemon, whose half that
talks to the kernel does not build on a Mac at all, and packages it for the
Pi. `.github/workflows/linux-audio.yml` does the same for the audio service,
whose ALSA half does not either, and packages it for arm64 and amd64.
`.github/workflows/t41-ptp.yml` runs the Teensy package's gate with the
board build, which wants a PlatformIO toolchain. `.github/workflows/ravenna.yml`
runs `aes67-profiles`, `aes67-core` and `aes67-ravenna` on Linux, because those
three have no Apple in them and a portability nobody ever tests is a claim
rather than a fact. None is a merge gate, so read their result on the pull
request: for the two Linux packages it is often the only check.

## Building

macOS only, and only because of the driver: `aes67-macos-driver`'s `project()`
declares OBJCXX, so configuring the root fails on Linux before anything builds.
The other CMake packages -- `aes67-profiles`, `aes67-core`, `aes67-ravenna`,
`aes67-linux-ptpd`, `aes67-linux-audio` -- configure and build on either system from their own
directory, and `ravenna-alsa-lkm` wants Linux and the running kernel's headers.

```bash
git clone --recurse-submodules https://github.com/JaumeAP/AES67-macOS-Linux.git
cd AES67-macOS-Linux
cmake -S . -B build && cmake --build build
ctest --test-dir build --output-on-failure
```

That builds the driver, which pulls the core in with it, and the test suites of
both, listed in `packages/aes67-macos-driver/Tests/CMakeLists.txt` and
`packages/aes67-core/CMakeLists.txt`. They need two submodules:
`external/doctest`, and `packages/t41-ptp` for its `ptp-bmca.h` and the PTP
fixtures. The third is the Linux AES67 daemon, which brings the RAVENNA kernel
module it drives along as a submodule of its own; on macOS only the
`RavennaSlaveInterop` test reads it, and is left out when it is missing. All of them want `--recurse-submodules` to be on disk.

`t41-ptp` is cross-compiled for an ARM Cortex-M7 and is not wired into the
CMake tree. Its host tests run on the Mac; its board build needs PlatformIO.

## Licences

The root `LICENSE` is GPL-3.0 and covers the code written for this project.
Everything vendored keeps the licence it arrived with. [`NOTICE`](NOTICE) says
which is which, subtree by subtree.
