# aes67-linux-audio

`aes67-audiod`, an AES67 service for Linux: it receives streams and plays them
on an ALSA sound card, and captures from one and sends. It is an ordinary
program in user space. There is no kernel module and no virtual sound card.

The network half is not new. RTP in both directions, PTP, SAP and SDP are the
code the macOS driver in this repository runs (`aes67_net_portable`,
`aes67-core`, `aes67-ravenna`), compiled for Linux. What this package adds is
the sound card, the resampler between the card's clock and the network's, and
the service around them.

## Installing

Each [release](https://github.com/JaumeAP/AES67/releases) from 0.1.4 on carries a
`.deb` for arm64 and one for amd64, built inside Debian 12, beside the disk image
for macOS. Between releases, each run of the `linux-audio` workflow keeps both for
90 days, as the zip files `aes67-audiod-arm64` and `aes67-audiod-amd64`; their
number is the one in the driver's `VERSION.txt`, which may be that of the last
release. For arm64:

    sudo apt install ./aes67-audiod_*_arm64.deb
    sudo mkdir -p /etc/aes67
    sudo cp /usr/local/share/doc/aes67-audiod/aes67-audiod.json /etc/aes67/
    sudo editor /etc/aes67/aes67-audiod.json
    aes67-audiod --check
    sudo systemctl enable --now aes67-audiod

Installing starts nothing. Without `/etc/aes67/aes67-audiod.json` the unit does
not start either.

To build it instead:

    sudo apt install build-essential cmake git libasound2-dev
    git clone --recursive https://github.com/JaumeAP/AES67.git
    cd AES67/packages/aes67-linux-audio
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build -j
    sudo cmake --install build --component audiod

The unit runs as a user of its own (`DynamicUser=`) in the group `audio`, with
one capability, `CAP_NET_BIND_SERVICE`, for PTP's ports 319 and 320, and with
the right to real-time priority up to 50. It can write nowhere.

## The configuration

`/etc/aes67/aes67-audiod.json`, or the file `--config` names.
[`examples/aes67-audiod.json`](examples/aes67-audiod.json) shows every key but
`tai_offset` and `grandmaster`, which go with `"clock": "system"`. A key that is
not known, a value out of range or a card channel given to two receivers is
refused, with the line or the key that is wrong. `--check` does only that.

| Key | |
|-----|---|
| `interface` | the network interface, `eth0` |
| `clock` | `ptp` or `system`, below. `ptp` when it is left out |
| `domain` | the PTP domain, 0 |
| `tai_offset` | seconds TAI is ahead of UTC, 37; for `system` when the kernel does not know |
| `grandmaster` | with `system`: the identity of the grandmaster the host follows, `00-1D-C1-FF-FE-12-34-56` |
| `status_port` | the port of the status page, 0 for none |
| `playback`, `capture` | the two sides of the card, below; either can be left out |
| `receivers`, `senders` | the streams, below |

A card side:

| Key | |
|-----|---|
| `device` | an ALSA name: `hw:0,0`, `plughw:1,0`, `default` |
| `rate` | 44100, 48000 or 96000; 48000 |
| `channels` | 1 to 128; 2 |
| `format` | `S32_LE`, `S24_3LE`, `S24_LE`, `FLOAT_LE`, `S16_LE`, or `auto` for the best the card takes |
| `period`, `buffer` | in frames; 256 and three periods |

A receiver says where its description comes from, with one of three keys, and
where its channels go:

| Key | |
|-----|---|
| `session` | a session name to wait for in the SAP announcements, of which only those count that come from the host they name as their origin |
| `sdp` | an SDP file |
| `url` | an `http://` or `rtsp://` address that gives the SDP |
| `name` | for the log and the status |
| `channels` | `{"3": 1, "4": 2}`: on the card's channel 3 the stream's 1, on 4 its 2 |
| `delay_ms` | how long the receiver holds packets back, for a network that delivers them unevenly; up to 1000, and less with short packets, 256 with 0.125 ms |

A sender is announced over SAP (RFC 2974) under its name:

| Key | |
|-----|---|
| `name` | the session's name |
| `address`, `port` | where to; 5004 |
| `encoding` | `L24` or `L16` (RFC 3190, RFC 3551); L24 |
| `rate` | 44100, 48000 or 96000, whatever the card runs at; 48000 |
| `ptime_ms` | 0.125, 0.25, 0.333, 1 or 4, the packet times of AES67-2018 section 7.2; 1. At 44100 a packet has as many frames as at 48000 and lasts that much longer, 1.088 ms for 1, as the SDP then says |
| `channels` | the card's channels in the stream's order, `[1, 2]` |

The stream's rate and the card's need not be the same: the resampler is there
anyhow. L16 and S16_LE are rounded without dither.

`systemctl reload aes67-audiod`, which is SIGHUP, reads the file again. Only
the streams that differ start again; when the interface, the clock or a card
changed, everything does. A file with errors
changes nothing and the log says what is wrong.

## The clock

A sender's RTP timestamps are the reference clock's own count of samples
(`a=mediaclk:direct=0`, RFC 7273 section 5.2), and its SDP names the
grandmaster that is followed (`a=ts-refclk:ptp`, section 4 there). When that is
another one, the stream is announced anew. A sender starts only once the clock
is locked. When the lock is lost later, it goes on by the host's own clock and
the status says `holdover`.

**`"clock": "ptp"`** follows the grandmaster inside this program, with the same
PTP slave the macOS driver has: software timestamps, no other daemon, and the
host's clock is left alone. It only measures how far the two are apart, and it
is locked once eight measurements in a row agree on that within a millisecond,
however far it is. A grandmaster whose clock counts TAI, as IEEE 1588-2008
section 7.2 wants of one with a real time source, is 37 seconds from a host that
keeps UTC, and one that counts from zero when it is switched on is decades from
it. Either is followed, and what is sent is stamped in its own timescale. When
one of the two clocks is set, the lock is gone and comes back by itself within
nine Syncs, a little over a second at the usual rate. How well the grandmaster
is followed is `deviation_ns` on the status page, and not `offset_ns`, which
says how far apart the clocks are.

**`"clock": "system"`** is for a host whose clock ptp4l and phc2sys already
hold to the grandmaster, and it is the one to use where timestamps have to be
right to the microsecond. The system clock counts UTC and PTP counts TAI. The
seconds between them are the kernel's own number when it has one, which phc2sys
gives it, and `tai_offset` when it has not: **37**, right since 2017 and until
the next leap second. The status says which of the two is used. The clock
counts as locked while the kernel says it is synchronised (`STA_UNSYNC` of
`adjtimex` is clear), which chrony or systemd-timesyncd bring about as well:
whether what disciplines it is the grandmaster, this program cannot see. For
the same reason it cannot find out the grandmaster's identity. Without
`grandmaster` in the file the SDP has no `ts-refclk` at all, and not an
invented one.

A sender's packets leave at the pace of the host's steady clock. With `system`
that is the disciplined one. With `ptp` it is the host's crystal: a host 50 ppm
off sends 50 ppm fast or slow, and the shared transmitter puts the timestamps
right in small steps, about one a minute.

## Between two clocks

A sound card has a crystal of its own, and no two agree. At 100 ppm apart, 48
kHz gains or loses 4.8 samples a second, and sooner or later any buffer between
them is full or empty. So every stream goes through a resampler whose ratio
follows the difference: `src/resampler/Resampler` (a windowed sinc, 128 taps, in
polyphase) steered by `src/resampler/RateLoop` (a slow proportional and
integral loop on how much waits between the network and the card). One for each
stream and not one for the card, because two senders may follow two clocks.

That folder is a library of its own, `aes67_resampler`, in standard C++ with no
dependencies. Another CMake program takes it, and nothing else, with:

```cmake
include(FetchContent)
FetchContent_Declare(aes67_resampler
    GIT_REPOSITORY https://github.com/JaumeAP/AES67-macOS-Linux
    GIT_TAG        <commit>
    GIT_SUBMODULES ""
    SOURCE_SUBDIR  packages/aes67-linux-audio/src/resampler)
FetchContent_MakeAvailable(aes67_resampler)
target_link_libraries(my_program PRIVATE aes67_resampler)
```

It is built as Release where no build type is given; the inner loops get `-O3`
in Release and RelWithDebInfo only.

What the resampler does to a signal, by `Tests/TestResampler.cpp`:

| | |
|---|---|
| THD+N, 20 Hz to 20 kHz | -150 dB, which is the rounding of the floats around it |
| THD+N, 44.1 to 48 kHz and back | -150 dB |
| Pass band to 20 kHz at 48 kHz | flat within 0.0001 dB |

With the loop at work the ratio moves a little, and how much depends on what it
has to go by. THD+N of 1 kHz in simulated time, the worst tenth of a second of
the eleventh and twelfth minute, with periods of 256, by
`Tests/TestStreams.cpp`:

| Packets | Clocks apart | Card's thread | |
|---|---|---|---|
| 1 ms | 100 ppm | on time | -151 dB |
| 1 ms | 100 ppm | up to 0.5 ms late | -150 dB |
| 1 ms | 3 ppm | on time | -132 dB |
| 4 ms | 100 ppm | on time | -144 dB |

The clocks that are nearly alike are the hard case: packet and period then slip
past each other once in two minutes, and the loop takes that for drift. Until it
has settled it is worse as well: with packets of 1 ms at 100 ppm, -119 dB in the
second minute, and from the fifth on -147 or better.

The loop finds a drift slowly and on purpose, as every change of the ratio is a
change of pitch: most of it within twenty seconds of the start, the rest over
minutes. In six simulated hours at up to 200 ppm either way the ring stays
within one packet of its level (`Tests/TestRateLoop.cpp`), and the shared
receiver's emergency brake, `RingGuard`, never has to act. When a clock steps,
the loop is quicker the further the level has gone. A step of 200 ppm at once,
with packets of 1 ms or 0.125 and `"period": 64`, moves the ring by 80 frames of
the 192 it has to spare, and interrupts nothing even when the thread is 2 ms
late. With packets of 4 ms it moves by more, 118 frames with periods of 256, so
those get a longer ring, below.

What was tried, in simulated time and at 48 kHz, is a step of 200 ppm after
nearly six minutes, up and down, playing and capturing: packets of 0.125, 0.25, 1
and 4 ms by periods of 64, 128, 256, 512 and 1024, with both threads on time,
with the card's up to 0.2, 0.5 or 2 ms late, and with the network's up to 1 or
0.5 ms late in the last two. Nothing is interrupted once a stream has started.
The suite tries four of these. For all of them, which takes minutes:

    build/TestAudiodStreams -ns -tc="The whole grid*"

A stream starts to play once it has been watched for 50 ms, at the level that was
there on average, so that packets or a thread that come unevenly do not keep it
from starting. With the packets and periods above, and either thread up to 2 ms
late, that is within 0.2 s of the first packet.

Some packets and periods do not go together, because the shared receiver's ring
is too short for both. `aes67-audiod` then does not play the stream and says so,
with a period that would do. At 48 kHz none is refused. With `period` one of 64,
128, 192, 240, 256, 480, 512, 1024, 2048 and 4096 these are:

| Stream | Packets | Card | Periods refused |
|---|---|---|---|
| 88.2 kHz | 4 ms | 44.1 kHz | 192, 480, 512 |
| 88.2 kHz | 4 ms | 48 kHz | 512 |
| 88.2 or 96 kHz | 4 ms | 96 kHz | 1024 |
| 96 kHz | 4 ms | 44.1 kHz | 480, 512, 4096 |
| 96 kHz | 4 ms | 48 kHz | 192, 480, 512 |
| 96 kHz | 1 ms or less | 44.1 kHz | 4096 |
| 192 kHz | 4 ms | 44.1 kHz | all but 1024 |
| 192 kHz | 4 ms | 48 kHz | all but 1024 and 2048 |
| 192 kHz | 4 ms | 96 kHz | all but 2048 and 4096 |
| 192 kHz | 1 ms | 44.1 kHz | 240, 2048, 4096 |
| 192 kHz | 1 ms | 48 kHz | 192, 240, 256, 4096 |
| 192 kHz | 1 ms | 96 kHz | 480, 512 |
| 192 kHz | less than 1 ms | 44.1 kHz | 2048, 4096 |
| 192 kHz | less than 1 ms | 48 kHz | 4096 |

### Latency

The buffers decide, and they also decide how late a thread or a packet may be
before it is heard. In frames, from card in to card out, for packets of 48:

| | default, 3 x 256 | 8 x 256 |
|---|---|---|
| Capture: a period, the rest of the card's buffer again in the ring, two packets | 864 | 2144 |
| Network and receiver | about 48 | about 48 |
| Playback: one packet and 4 ms in the ring, and the card's buffer | 1008 | 2288 |
| Two resamplers | 128 | 128 |
| Together, at 48 kHz | 43 ms | 96 ms |
| Measured on snd-aloop, with the filter of 96 taps there was before, 0.7 ms less for the two | 46 ms | 100 ms |

`"period": 64` brings the default down to a quarter for the card's share, for
hardware and a kernel that keep up with it. The ring's part does not go below
4 ms on either side, at 44.1 and 48 kHz.

Packets of 4 ms add more to playback than their own length, for a clock that
steps: half a packet, what the step moves the level by, and 0.7 ms for a thread
that is late, instead of those 4 ms. With stream and card at 48 kHz that is 1.7
ms more with a period of 64, 128, 256, 512 or 1024, 1.4 ms with 240, 2.5 ms with
480 and 4.8 ms with 192.
Packets of 1 ms or less pay nothing. At 192 kHz some get less than 4 ms, where
the shared receiver's ring has no room for it, but never less than a step needs.

## Watching it

One line in the journal for each change of state. For the rest, with
`status_port` in the file:

    curl http://127.0.0.1:9067/status

The page answers this host only and is only for looking: nothing can be changed
over HTTP. It has the clock (`state`, `grandmaster`, `offset_ns`,
`deviation_ns`, `note`), both sides of the card (`state`, format, `xruns`,
`error`) and for every stream its `state`, `error`, `packets`, `lost`,
`refused` (packets that came and are not what the SDP describes, or that a
sender could not get onto the network), `late`, `interruptions` (how often this
program had to start the stream again), `drift_ppm` (how much faster the
network's clock is than the card's), `ring_frames` and `ring_target`.

A card that is unplugged or busy is tried again every two seconds. A stream
that cannot be played, for its format or its address, says why and leaves the
others alone.

## What is checked, and where

`scripts/gate.sh` builds the package and runs its suites. All but
`src/AlsaCard.cpp` and `src/main.cpp` builds and is tested on macOS too, with a
card and a clock that are made up.

Two kinds of suite need something of the machine:

    sudo ip link set lo multicast on        # label "network", on Linux
    sudo modprobe snd-aloop                 # label "alsa"
    sudo ctest --test-dir build -L alsa

The second plays a tone into a loopback card, has the service capture it, send
it over multicast, receive it and play it on another loopback card, and records
that. For two minutes, and then for three minutes each with the two cards 100
ppm off, one fast and the other slow, and the other way round: no sample is
missing, and every tenth of a second is still a sine.

This has run on Ubuntu 24.04 in a virtual machine, against itself. It has not
been run against other makers' AES67 equipment or on a hardware sound card, and
this README will say so until it has.
