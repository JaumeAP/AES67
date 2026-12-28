# AES67 macOS Audio Driver

> **EXPERIMENTAL SOFTWARE — USE WITH CAUTION**
>
> This is a work-in-progress open-source AES67 audio driver for macOS. The RX (receive) path has been **verified working with real AES67 hardware** (Riedel Artist intercom system) and audio successfully flows into DAW software (Reaper). The TX (transmit) path has been built but not yet tested with real hardware.
>
> **Production use is not recommended without thorough testing in your environment.** This project is under active development.

A work-in-progress open-source virtual audio driver for macOS that aims to provide AES67 network audio support. Built as a user-space AudioServerPlugIn using the libASPL framework.

## Where the portable code went

The platform-free core is no longer here. It is the sibling package
`packages/aes67-core`, which this one pulls in with `add_subdirectory`: SDP
parsing, the RTP wire header, the jitter buffer and packet pool, the
media-clock PLL, channel mapping, compatibility profiles
and stream configuration. It used to live in a repository of its own, which no
longer exists, and arrive as the `external/aes67-core` submodule; the monorepo
made it a package instead.

It moved out because while it lived here, every other implementation that
wanted a jitter buffer had to consume a macOS driver. The ESP32-P4 firmware, a
Linux daemon and this driver are peers.

What stays here is what is genuinely macOS — the `AudioServerPlugIn`, libASPL,
the CoreAudio clock sources, the Accelerate codec — plus `aes67_net`, the socket
layer, which is portable in practice but is not the core's business and which
supplies the three `NetworkUtils` symbols the core declares without
implementing.

Clone with `--recurse-submodules`, or run `git submodule update --init
--recursive` afterwards. Two submodules are needed, both from the root of the
monorepo: `external/doctest` for the tests, shared with the core, and
`packages/t41-ptp` for the core's `ptp-bmca.h` and the PTP fixtures.
`scripts/gate.sh` runs the core's own contract check, so a platform header
finding its way in fails here too.

### What consuming it costs

This repository is GPL-3.0, and that stays. A project that links `aes67_core`
or `aes67_net` and is then **distributed** — firmware on a board handed to
someone, a binary shipped — has to be GPL-3.0 too, sources included. Used
in-house, on your own machines and boards, the licence obliges nothing.

So the split above is an offer of code, not an offer of terms. If a consumer
cannot be GPL, the options are the usual ones: reimplement the part it needs,
or keep it in-house. `dts-dsp`, the DTS decoding library, is LGPL-2.1 instead
and is the easier dependency for a closed consumer — linking is what that
licence exists to permit.

The split is checked, not asserted: `scripts/gate.sh` fails if anything
reachable from `aes67_core` — including through a header two levels down —
includes an Apple framework or a socket header. That check earned its place
immediately: the first version of the list was drawn from the `.cpp` files
alone and got five entries wrong, because `SimpleRTP.h` opens sockets and
`PTPClockSource.h` reaches CoreAudio without either showing up where you would
look for it.

## Current Status

**Verified Working (Real Hardware):**

- **RX Path Tested with Riedel Artist:** Audio successfully received from Riedel Artist intercom system via AES67 multicast and recorded in Reaper
- Multicast interface binding verified on multi-NIC machine (correctly binds to specified interface)
- L24 encoding at 48kHz, 1ms packet time verified working with professional broadcast hardware

**What has been built and passes synthetic tests:**

- The code compiles on Apple Silicon (arm64) with zero warnings
- The driver installs and loads into coreaudiod without crashing
- The device appears as "AES67 Device" in Audio MIDI Setup
- 128 input + 128 output channels are reported to the system
- RTP receiver: joins multicast, decodes L16/L24, writes to ring buffers
- RTP transmitter: reads from ring buffers, encodes L16/L24, sends multicast. It
  reads as much from one channel as from the others, and puts them level when an
  overrun has left some of them ahead (`RingsInStep`)
- Lock-free SPSC ring buffers bridge network and Core Audio IO threads
- IO handler reads/writes Core Audio buffers in the real-time callback
- Lock-free jitter buffer absorbs network timing variation (configurable depth, 32–4096 slots)
- Stream manager handles RX/TX stream lifecycle, channel mapping, and SDP import/export
- Stream configurations persist across reboots (stored in `/Library/Application Support/AES67Driver/`)
- RT-safe interface boundary prevents accidental mutex access from the audio callback at compile time
- Multicast receiver can bind to a specific network interface (prevents duplicate packets on multi-NIC machines)
- RTP threads are deferred to Core Audio IO lifecycle (zero idle CPU when no client is running)
- PTP slave-only implementation written (IEEE 1588 message exchange, offset/delay calculation, lock detection)
- Discovery both ways: SAP in and out, RTSP DESCRIBE as client and server, DNS-SD browsing
- NMOS IS-04 registration and IS-05 connection management, against loopback registries and controllers

### What macOS asks of a plug-in, and where this stands

Checked against the `AudioServerPlugIn.h` of the installed SDK and Apple's own
notes, on macOS 26:

- **The sandbox.** A plug-in "may only read files in its bundle" and may write
  nowhere but the system's cache and temporary directories. This driver reads
  its settings from `/Library/Application Support/AES67Driver/` and
  `~/Library/...`, which the sandbox does not owe it: the Manager app writes
  those files and the driver reads them, and a read that fails leaves the
  defaults, which is why it has always worked. The one thing the driver has to
  **persist** -- the NMOS node id, which has to survive a restart -- goes
  through `aspl::Storage`, the host's own storage operations, and not through
  a file.
- **`AudioServerPlugIn_ResourceBundle`** is a path relative to the bundle, per
  the header. It is the empty string here, meaning this bundle.
- **`AudioServerPlugIn_MachServices`** is not declared, because nothing here
  opens a Mach service.
- **Local Network.** The driver's multicast runs inside `coreaudiod`, so the
  permission that matters is `coreaudiod`'s, not this bundle's; there is no
  key a plug-in can set for it. The Manager app declares its own
  `NSLocalNetworkUsageDescription` and lists every service type it browses in
  `NSBonjourServices` -- exhaustive since macOS 15, and silent when it is not.
- **Signing.** Ad-hoc is what `build.sh` does and what a local build needs;
  Apple has announced no change to that. Distribution wants Developer ID and
  notarisation, which `build-dmg.sh` prints the command for.
- **Minimum version** is 13.0, in one place per artifact and the same number
  in all of them.
- Which of those run is the compatibility profile's to say, not a constant: SAP under every profile; DNS-SD browsing and the RTSP DESCRIBE server under AES67 and RAVENNA; the NMOS node under RAVENNA and ST 2110. Dante and the Dolby profiles get SAP and nothing else. `CompatibilityProfile::usesSap`, `usesDnsSdRtsp`, `usesNmos`; applied in `AES67Device::Initialize()`, so a profile change takes effect when the driver next loads
- Test sender/receiver tools exercise the network path over loopback
- The test suites here are listed in `Tests/CMakeLists.txt`, and the platform-free core's own in `packages/aes67-core/CMakeLists.txt`
- IO handler benchmark exists for real-time performance characterisation
- Doxygen API documentation can be generated via `make docs`
- Flexible configuration: supports interface name ("en0") or IP address, auto-detects if not specified
- Multiple config search paths: environment variable, user-level, and system-wide

**What has NOT been tested:**

- TX path (sending audio to AES67 devices) — code written but not verified with real hardware
- PTP synchronization with a hardware network clock source — the PTP slave has locked to `ptp4l`, but has never been tested against a hardware PTP grandmaster
- The configurable jitter buffer under varied network jitter conditions
- Long-term stability under real workloads
- Multi-device synchronisation
- Sample rates beyond 48kHz in practice
- The Manager app controlling live streams
- NMOS against a commercial registry or controller — only against our own loopback fixtures

There is a meaningful gap between "paths exercised with test tools" and "works with real audio." This project has not yet crossed the second threshold.

## Known Limitations

### PTP — Code Written, Not Tested Against Real Hardware
The PTP subsystem has two layers:

- **Media clock recovery (implemented):** `PTPClock` correlates RTP timestamps with local time per AES67-2018 Section 8.2. A Phase-Locked Loop tracks clock drift between the remote source and local audio hardware, and the reference-point history is what a drift ratio would be calculated from. Nothing consumes that ratio: there is no resampler in the receive path, and `StreamManager::validateSampleRate` refuses a stream whose rate differs from the device's, which is what AES67 assumes anyway — every node locks its media clock to the same grandmaster, so the nominal rate is shared. Compensating the drift that is left, on a Mac whose hardware clock no grandmaster disciplines, is the part that is not written. In local-clock fallback mode this is sufficient for single-device operation — audio can flow through the driver using local timing.

- **Network PTP synchronisation (tested against software grandmasters only):** `PTPSlave` implements IEEE 1588 slave-only mode — Sync/Follow_Up/Delay_Req/Delay_Resp message exchange, offset and path delay calculation, a least-squares line through the last eight offsets, and frequency drift estimation. It is locked once eight measurements in a row are within a millisecond of that line, however far the grandmaster's clock is, and a clock that is set takes the lock away until eight agree again (`PTPOffsetTracker`). It joins the 224.0.1.129 multicast group on ports 319/320 and moves no clock: `PTPDInterface` hands the offset to `PTPClock::getLockedTime`, which a sender's RTP timestamps are counted from. It has locked to `ptp4l`, but this code has **never been tested against a hardware PTP grandmaster**. While the PTP ports cannot be opened it runs on the local clock and tries again every five seconds, and so does an instance that may become grandmaster (`PTPArbitrator`). (An earlier note here said that needed root: it does not. On macOS 26.6.2 an unprivileged process binds UDP 319 and 320 without trouble — measured, along with 80 and 443.) Until verified with real hardware, multi-device synchronisation should not be relied upon.

  Interoperability with a foreign grandmaster rests on the intervals being the master's to announce (IEEE 1588-2008 §7.7.2.4, §9.5.11.2): `PTPSlave` follows the `logMinDelayReqInterval` carried in Delay_Resp and the `logAnnounceInterval` carried in Announce, falling back to its configured values until a master advertises something usable and refusing anything outside 1/32 s to 32 s (`followAdvertisedIntervals`, `minLogInterval`/`maxLogInterval`). It also checks `majorSdoId`, the top nibble of octet 0, so a gPTP master on the same domain is no longer followed as if it belonged to this profile (`enforceMajorSdoId`, default on). `PTPMaster` in turn advertises the intervals it actually sends, instead of the hard-coded 2^0 = 1 s it wrote into every message while sending Sync eight times a second.

  Both delay mechanisms are implemented. End to end (Delay_Req/Delay_Resp with the master) stays the default, which is what an AES67 grandmaster expects; `PTPSlaveConfig::delayMechanism = DelayMechanism::PeerToPeer` switches to peer delay (IEEE 1588-2008 §11.4), where the port joins 224.0.0.107, measures the link to its neighbour with `Pdelay_Req`/`Pdelay_Resp`/`Pdelay_Resp_Follow_Up` and feeds that link delay into the same offset arithmetic. It also answers a neighbour's `Pdelay_Req` (`respondToPdelayReq`), since a peer-to-peer port that stays silent leaves the other end unable to measure anything, and it measures the link whether or not a grandmaster has been chosen.

- **Requiring the lock:** with "Refuse audio until the clock locks" on, a stream whose domain's clock is not locked is taken and waits: it is listed, saved and can be moved or removed like any other, it carries no audio, and it starts by itself when the clock locks (`StreamManager::startLockedStreams`, which looks five times a second while a stream waits). This holds for saved streams at start-up too. The clock of a domain starts with the first stream on it, waiting or not, and then runs until PTP is switched off or the driver goes, also with no stream left: other devices may follow it, and a stream that comes back finds it locked (`StreamClocks`). A receiver whose source moves to another domain waits for the clock of that one, also when nothing else changes. A stream that has started goes on when the lock is lost later: a sender keeps counting its timestamps from the last ones, and an interruption would be worse than a clock that drifts slowly. What a stream is doing is in `StreamInfo::state`: idle, waiting for the lock, running, or failed to start. IS-04 and IS-05 have no word for it, so there they are active, as the controller set them up.

### Saved Streams
Streams are saved in `streams.json` at every change. A save writes a new file next to it and then gives it that name, so a crash or a full disk leaves the old file whole; where `streams.json` is a link, the file it points to is replaced (`TextStore`). Where the folder takes no new file and `streams.json` can be written, it is written over, which the log says. What is written is put whole in another file first, and if a crash cuts `streams.json` short the next start takes the streams from there, which the log says too. A `streams.json` that somebody has repaired since counts for itself. That other file is in `~/Library/Application Support/AES67Driver` of the user that runs the driver, and is named after the whole path of `streams.json`, with `%2F` for each `/` and `.whole` at the end; if that folder takes no file, a crash can cost what `streams.json` had. That is so for the installed driver, since `coreaudiod` runs as a user whose home takes no files. Nothing is saved before the file has been read. An entry that a start does not load (it is disabled, another stream has its channels or its id, the profile or the sample rate does not allow it, or it cannot be read) stays in the file as it was, through every later save, until its stream is removed or the same stream is added again; the next start tries it again. A file that cannot be read as a list of streams is left where it is and copied to `streams.json.bak`, or to `streams.json.damaged` when the first has a good list or cannot be read; where neither can be written the copy goes to that same folder, under such a name, and if it cannot be made there either nothing is saved over the file. An empty file is not copied: it has nothing to lose. The two test streams are added only on a machine that has no such file.

### Audio Path — Exercised Synthetically Only
The RTP receiver/transmitter, jitter buffer, IO handler, and ring buffers have been exercised with test sender/receiver tools over loopback, but never with real audio content or real AES67 network traffic. Codec paths (L16/L24) are covered by unit tests but not verified for audible correctness.

### Manager App — UI Only
The SwiftUI Manager app renders its interface but has not been tested controlling actual streams. Whether any of it functions beyond displaying placeholder data is unknown. The UI includes screens for:

- Stream management
- Channel mapping
- PTP diagnostics
- Network Routing: an NMOS IS-04/IS-05 controller across every node on the link, this Mac included.

## Architecture

```
AES67Driver/
├── Driver/                  # AudioServerPlugIn (libASPL)
│   ├── AES67Device          # Core Audio device declaration
│   ├── AES67IOHandler       # Audio I/O callbacks (lock-free design)
│   ├── PlugInMain           # AudioServerPlugIn entry point
│   └── SDPParser            # SDP file parser (RFC 4566)
├── NetworkEngine/           # Network audio code
│   ├── RTP/
│   │   ├── SimpleRTP        # RTP socket layer (RFC 3550)
│   │   ├── RTPReceiver      # Packet receive + decode
│   │   ├── RTPTransmitter   # Packet encode + send
│   │   └── LockFreeCircularJitterBuffer
│   ├── PTP/
│   │   ├── PTPClock         # Media clock recovery (AES67 Section 8.2)
│   │   ├── PTPSlave         # IEEE 1588 slave-only (software grandmasters only)
│   │   ├── PhaseLockedLoop  # Audio clock drift tracking
│   │   ├── PTPDInterface    # PTP interface (stub fallback available)
│   │   └── StreamClocks     # Which clocks run, and which streams wait for one
│   ├── StreamManager        # RX/TX stream lifecycle, IO-gated start/stop
│   ├── RepeatingTask        # The thread that looks whether a clock has locked
│   └── Discovery/           # Finding streams, and being found
│       ├── SAPListener      # SAP announcements in (RFC 2974)
│       ├── SAPAnnouncer     # our own transmit streams announced
│       ├── RTSPClient       # DESCRIBE against a device that publishes one
│       ├── RTSPServer       # DESCRIBE for our own streams
│       ├── SDPFetcher       # an SDP from a file, http:// or rtsp:// URL
│       ├── MDNSBrowser      # DNS-SD browsing over the system responder
│       ├── NMOSRegistrationClient  # IS-04 node/device/sender/receiver
│       ├── ConnectionAPIServer     # IS-05 connection management
│       └── RTCPMonitor      # sender reports from the streams we receive
├── Shared/                  # Common components
│   │                        # (RingBuffer.hpp and the rest of the portable
│   │                        #  pieces live in packages/aes67-core)
│   └── Types.h              # Common data structures
├── Tools/                   # Test utilities
│   ├── AES67TestSender      # Sends RTP test packets over loopback
│   └── AES67TestReceiver    # Receives and validates RTP packets
└── Tests/                   # Unit & integration tests
```

## Code Specifications

These describe what the code is written to target, not what has been verified with real hardware.

| Feature | Code Target | Status |
|---------|-------------|--------|
| Channels | 128 in/out | Reported to system |
| Sample Rates | 44.1kHz - 384kHz | Declared to HAL, 48kHz verified |
| Bit Depths | L16, L24 | L24 verified with real hardware |
| RTP RX Path | Multicast join, decode, jitter buffer | **Verified with Riedel Artist** |
| RTP TX Path | Encode, multicast send | Exercised with test receiver, not hardware-verified |
| Jitter Buffer | Configurable 32–4096 slots, lock-free | Working in production use, default 256 |
| Multicast Binding | Interface-specific via IP_MULTICAST_IF | **Verified working on multi-NIC** |
| IO Lifecycle | RTP threads start/stop with Core Audio IO | Implemented, verified in DAW |
| RT-Safe Boundary | Compile-time separation of RT/non-RT paths | Implemented |
| Media Clock Recovery | RTP↔time correlation, PLL, drift tracking | Implemented, uses local clock fallback |
| PTP Network Sync | IEEE 1588 slave-only (PTPSlave) | Has locked to `ptp4l`, never tested against a hardware PTP grandmaster |
| Stream Persistence | JSON config in /Library/Application Support/ | Implemented, survives reboot |
| Interface Config | Name ("en0"), IP, or auto-detect | **Implemented** |
| Driver Transport | AudioServerPlugIn | Loads into coreaudiod |

## Building

### Prerequisites

```bash
brew install cmake

# Install libASPL (AudioServerPlugIn framework)
brew tap gavv/gavv
brew install libaspl
```

### Build & Install

```bash
git clone https://github.com/maxajbarlow/AES67_macos_Driver.git
cd AES67_macos_Driver

mkdir build && cd build
cmake .. -DCMAKE_BUILD_TYPE=Release
make -j

# Run tests
ctest --output-on-failure

# Generate API docs (requires doxygen)
make docs

# Install the driver
sudo cp -R AES67Driver.driver /Library/Audio/Plug-Ins/HAL/

# Restart Core Audio to load the driver -- killall, not `launchctl kickstart`:
# macOS 14.4 made kickstart-ing coreaudiod refuse even as root ("Operation not
# permitted while System Integrity Protection is engaged"). coreaudiod is
# launchd's own, KeepAlive-managed, so killing it is enough -- launchd
# restarts it.
sudo killall coreaudiod

# Verify it appears
system_profiler SPAudioDataType | grep -A 5 "AES67"
```

### NMOS (IS-04 / IS-05)

The driver registers itself with an NMOS registry when it finds one, and
accepts connection management over IS-05.

- **IS-04 registration** (`NMOSRegistrationClient`): the registry is found by
  DNS-SD (`_nmos-register._tcp`) or configured by hand; the driver then
  registers a node, a device, one sender per transmit stream and one receiver
  per receive stream, and keeps the registration alive with the heartbeat the
  specification asks for. Resource ids are derived, not random, so a restart
  re-registers the same node rather than a second one.
- **IS-05 connection management** (`ConnectionAPIServer`): a small HTTP
  endpoint serving `/x-nmos/connection/v1.1/`. Controllers read
  `constraints`, `staged` and `active` for each sender and receiver, read a
  sender's `transportfile` (the SDP), and PATCH a receiver's `staged` to
  re-point it — by transport parameters, or by handing over an SDP. All three
  activation modes are served: immediate, and scheduled relative or absolute,
  the scheduled ones answered 202 and applied when their time arrives. The
  `bulk` endpoints take a POST. `active` is read-only.

  What the specification means is decided by `aes67-ravenna`'s `ConnectionApi`,
  not here: this server owns the socket, the driver's senders and receivers and
  the patches that reach the driver, and hands the request to the one
  implementation of IS-05 in the tree. There used to be two, and they had
  drifted — measured against the AMWA IS-05-01 suite, 57 of 61 against that one
  and 15 against this, over nine separate causes. Both pass all 61 now.

Both are exercised by `TestNMOSRegistration` and `TestConnectionAPI` against a
registry and a controller made of loopback sockets, and the Connection API by
the AMWA `nmos-testing` IS-05-01 suite over loopback, which it passes whole: 61
of 61. Neither has been tested against a commercial NMOS registry or
controller.

#### The control plane is always on

Whenever the AES67 device is active, the driver serves an IS-04 Node API
(`NodeAPIRouter`) and an IS-05 Connection API (`ConnectionAPIServer`) over
plain HTTP on an ephemeral port bound to all interfaces, and advertises itself
as `_nmos-node._tcp` over mDNS (`NodeAdvertiser`). Neither is opt-in and
neither has authentication: any peer on the segment can read the node and
re-route its receivers. That is what a RAVENNA card on the same link does, and
it is the point — a Mac nobody can route is not a device on the network — but
it is worth knowing before putting this on a link you do not control.

The server is deliberately small: a request is bounded to 64 KiB, the client
socket carries a 2 s timeout, and one client is served at a time. A stalled
peer therefore delays the control plane and nothing else; the audio path never
waits on it. Every answer carries the CORS headers a browser-based controller
needs, and `OPTIONS` is answered, so such a controller can both read the node
and activate on it. Until 2026-09-13 only GETs were answered cross-origin, on
purpose: withholding the preflight was what stopped an arbitrary page from
re-pointing the device's audio. That was given up so that this server and
`aes67-ravenna`'s answer identically; it never protected anything that was not
a browser.

Registering with a registry is the separate, opt-in half, and stays off until
`nmos.json` turns it on.

The endpoint has no authentication — IS-05 does not define one at this level —
so it is only as safe as the network it is on, a browser on that network now
included. A receiver only follows an unsolicited SAP announcement when the
announcement comes from the host the stream is already bound to, and within a
second. When that host restarts and announces its session anew, under another id,
the receiver follows after six seconds without packets, counted from when the
host is heard again. While the old session is still being announced it waits a
minute. While packets arrive it does not leave its session for another one of the
same name. A receiver that a controller pointed somewhere stays there: what was
announced at that moment takes it back only when it changes. That is forgotten
when the driver starts again.

### The PTP daemon (`aes67ptpd`)

`Daemon/aes67ptpd.cpp` builds a small daemon that runs one PTP engine for the
host and publishes offset, path delay and lock state on a Unix-domain socket
(`/var/run/aes67ptpd.sock`, wire format in `Shared/PTPServiceProtocol.h`).
While that daemon is locked, `PTPDInterface` reads it instead of running a second
PTP engine inside coreaudiod. While it cannot be read, because it is not there,
waits to be approved in System Settings, speaks another version or measures
another domain, the engine inside coreaudiod measures the network's clock itself.
It does so too once a daemon that answers has had no lock for five seconds, as
one on an interface with no master. The daemon takes over again when it is
locked and not before, so a slave with a lock never gives it up for nothing.
When the slave takes over the lock is lost for the seconds that it needs to find
its own; a sender counts on meanwhile, on the same clock. If the two are locked
to different grandmasters the daemon's is the one of the host, and a sender on
the air moves to it once.

It is a LaunchDaemon for lifecycle, not for privilege: one engine per host
rather than one per process, alive across coreaudiod restarts and plugin
reloads, and readable by the Manager app at the same time. A reader stops
believing a status older than two seconds, so a daemon that dies cannot leave
a stale offset looking like a lock.

Started as root it drops to `nobody` as soon as the status socket and the PTP
sockets exist, so the part that runs for the life of the machine — parsing
packets off an unauthenticated multicast group — never runs privileged.
Started unprivileged it stays that way, and needs a `--socket` path it can
write.

```bash
cmake --build build --target aes67ptpd
sudo ./build/aes67ptpd --interface en0 --domain 0 --verbose
```

The Manager app ships it inside its own bundle, at
`Contents/MacOS/aes67ptpd` with its launchd plist in
`Contents/Library/LaunchDaemons/`, and registers it with `SMAppService` when
the driver is installed -- nothing is copied into `/usr/local` or
`/Library/LaunchDaemons`. Registering asks for approval once, in System
Settings > Login Items; the Uninstall button unregisters it.

### Validate the installed driver

`scripts/validate-hal.sh` checks the plugin the way Core Audio itself sees it,
never through this source tree: the installed bundle in
`/Library/Audio/Plug-Ins/HAL` and its signature, whether `coreaudiod` is
running, what `system_profiler` reports, the last ten minutes of `coreaudiod`
log lines mentioning the plugin, and then `HALValidate`, which drives the
device through Apple's HAL client API -- the same
`AudioObjectGetPropertyData` / `AudioDeviceStart` path HALLab uses.

`HALValidate` lives in `Eines/packages/macos-audio-development/tools` since
2026-09-16: it links no driver code and checks whatever `coreaudiod` has
loaded, so it is not this repository's to own. The script finds it in the
usual checkout, or takes `HAL_VALIDATE`.

```bash
cmake -S <eines>/packages/macos-audio-development/tools -B <same>/build
cmake --build <same>/build --target HALValidate
scripts/validate-hal.sh
```

`HALValidate` checks the property contract (name, manufacturer, UID, model
UID, transport type, alive, clock domain), the timing properties (latency and
safety offset per scope, buffer frame size inside its advertised range), the
streams (count, channel configuration, virtual and physical formats,
available formats), sample-rate negotiation (every advertised rate is set and
read back, then the original restored), and a live IOProc run (callback rate
against the buffer size, monotonic sample time, device clock against the wall
clock). Exit status is non-zero if any check failed. It takes `--list`,
`--uid`, `--name`, `--id`, `--seconds`, `--skip-io`, `--skip-rates` and
`--force-io`.

Opening a device that has input streams goes through TCC, and from a terminal
without microphone access the open blocks instead of prompting -- so the IO
section is skipped with an explanation unless that access is granted in
System Settings > Privacy & Security > Microphone.

### Build Manager App

```bash
cd ../aes67-macos-manager
./build.sh
open AES67Manager.app
```

## Standards Research

Notes in `Docs/` on what this driver interoperates with, and where it
actually stands against each standard:

| Document | Topic |
|---|---|
| `audio_over_ip_standards_landscape.md` | Which AoIP standards exist alongside AES67 (Dante, RAVENNA, Livewire+, Q-LAN, WheatNet-IP), which are reachable by implementing AES67, and which — AVB/TSN and Milan — are a different family entirely and are not |
| `st2110_30_vs_aes67.md` | SMPTE ST 2110-30 as a constrained subset of AES67: its six conformance levels, the RTP timestamp offset rule, where this driver already meets Level A, and what a configurable transmit packet time would unlock |

## Why No Kernel Extension Required

This driver uses Apple's AudioServerPlugIn architecture:

- Runs entirely in user space within coreaudiod
- No SIP changes or "Reduced Security" boot mode required
- Standard file copy installation
- Apple-supported approach for modern macOS

## Help Wanted

This project needs real-world testing before any audio claims can be made. If you have access to:

- AES67 network audio devices
- Dante-enabled equipment
- RAVENNA systems
- Professional audio software (Logic Pro, Pro Tools, etc.)

Please try building and testing. Open GitHub issues with detailed results — even "it didn't work" reports are valuable.

## Contributing

Contributions welcome, especially:

- **Hardware testing reports** (most needed)
- Bug fixes with reproduction steps
- Testing PTPSlave against a real IEEE 1588 grandmaster
- Testing multicast interface binding on multi-NIC setups
- DAW compatibility testing (Logic Pro, Pro Tools, Ableton, etc.)

### Guidelines

- C++20 standard
- Maintain lock-free audio thread safety
- Add unit tests for new code

## License

MIT License - See LICENSE file.

### Dependencies

- **libASPL**: MIT License - AudioServerPlugIn framework

## Acknowledgments

- [libASPL](https://github.com/gavv/libASPL) - Modern C++ AudioServerPlugIn framework
- AES67-2018 specification
- RFC 3550 (RTP), RFC 4566 (SDP), RFC 2974 (SAP)

---

*This is experimental software. The RX path has been verified with real AES67 hardware (see Current Status); everything else — TX, network PTP, the Manager app — compiles, loads and passes synthetic tests only.*
