# aes67-linux-ptpd

A PTP grandmaster for Linux, written to be the clock of a word clock box on a
Raspberry Pi Compute Module 5.

The CM5's ethernet keeps a PTP hardware clock, and that clock has an input for
a pulse. That is the whole reason this package exists: the kernel exposes it as
`/dev/ptpN`, the NIC stamps packets against it, and a master that announces
that clock is announcing the same time its timestamps are taken from. A daemon
reading `CLOCK_REALTIME` instead would be announcing one clock and stamping
with another. Any other machine whose NIC has such a clock will do too; without
an input for the pulse, as on a Pi 5, it can only run free.

It is a master and never a slave. It listens before it says anything, gives way
to a better master, and comes back when that one is gone.

## What it sends

- **Announce**, at the profile's rate, carrying the dataset the election
  compares: priority1, priority2, the clock class and accuracy, and this
  clock's identity, built from the interface's MAC. Its originTimestamp is
  zero, as IEEE 1588-2008 13.5.2.1 allows: see "The Compute Module 5" for why
  the clock is not read.
- **Sync** and **Follow_Up**, two-step. The Sync goes out and the NIC reports
  when it left; that number is what the Follow_Up carries. The next Sync waits
  for it, `--tx-timeout-ms` at most. When no transmit timestamp comes back, no
  Follow_Up is sent at all -- a Follow_Up carrying a time nobody measured is
  worse than a missing one.
- **Delay_Resp**, to each Delay_Req, carrying the hardware receive timestamp
  and the requester's port identity.

All of it is PTP 2.0 (minorVersionPTP 0), over UDP and IPv4. The delay
mechanism is the end-to-end one. Peer delay is not answered, so the `gptp`
profile is refused.

## Who is the master

The election is the one of IEEE 1588-2008 9.3, with the comparison and the
table of masters that the macOS driver of this repository uses.

- It listens for three announce intervals before its first message.
- Another master counts from its second Announce, and until it has been silent
  for three of its own intervals.
- While a better one is there it is passive: no Announce, no Sync, no
  Delay_Resp. It goes on following its own reference, so that it is ready.
- A master whose Syncs do not go out, or get no transmit timestamp, cannot be
  followed, and while it announces nobody takes its place. After ten such Syncs
  in a row, two seconds without timestamps, about one when they do not go out,
  or about nine with `conservative`, it stops and listens for six announce
  intervals. If there is nobody else it tries again at once.
- If there is, it gives way to it, also to a worse one, and then tries again:
  the first time a minute after it stopped, and then, when it has had to give
  way since the stop before, after twice as long each time, up to an hour. One
  timestamp is enough to stay the master. If none comes
  it stops after ten Syncs as before, and the slaves have had two masters until
  its second Announce and then none for three announce intervals. The waits
  start again at a minute when the next stop comes more than the last of them
  after the Syncs first worked again, whether or not the box was master all that
  time, or when the link has been down and up.
- When the link comes back it joins the PTP group again, because a switch with
  IGMP snooping has forgotten it. A switch that keeps a new link blocked for a
  while (spanning tree without edge ports) may lose that too, and then nothing
  is heard until the next IGMP query.
- Run no other PTP program on that interface, not even one that only listens.
  The kernel tells the switch that the machine is in the group when the first
  program joins it, and that it has left when the last one leaves. With another
  one in it, joining again when the link comes back tells the switch nothing.

For two boxes, run one of them with `--preset standby`. Priority1 is compared
before the clock class: the standby takes over when the first box is silent,
not when it has only lost its reference. Both boxes put their pulse on the
second, but neither knows which second it is. When the standby takes over the
slaves jump by whole seconds, unless somebody has set both clocks.

A slave must not think itself better than the standby. `ptp4l` compares its own
priority1 even when it is slave only: with the 128 it starts with it follows the
first box and not the standby, which is at 200. Set `priority1 255` in it.

## Locking it to a reference

A NIC clock left alone free-runs on its crystal. Every device on the network
then agrees with it to the nanosecond and the whole network drifts together,
away from the studio. `--reference` is what fixes that:

    sudo ./build/aes67-ptpd --interface eth0 --reference

It asks the PHC for external timestamps (`PTP_EXTTS_REQUEST2`) and steers the
clock to the edges it gets, through `clock_adjtime`. The servo is not a new
one: it is `packages/t41-ptp`'s `ptp-servo`, the same loop the Teensy box runs
against its word clock, with the same 100 ppm bound.

The edge has to be stamped by the PHC, not by the kernel. That is a separate
capability from stamping packets -- a NIC can do one and not the other -- so
check before wiring anything:

    cat /sys/class/ptp/ptp0/n_external_timestamps

Zero means this path does not exist on that board, and the daemon says so and
stops rather than falling back to `/dev/pps`, which stamps against
`CLOCK_REALTIME`: disciplining one clock while announcing another is the error
the whole design is trying to avoid.

What it wants on that pin is one pulse per second. A word clock is 48 kHz and
has to be divided down first, in hardware.

- The pulse is found wherever in the second it is: the clock is stepped until
  it is within 2 ms, and slewed from there. Nearer than that it is never
  stepped. It is locked after ten edges in a row inside the lock window, which
  takes about half a minute from the start.
- A slew that does not bring the clock as near as it was meant to in the time it
  lasted means that its frequency is not known well, and then it is measured
  again.
- An edge is believed when it is a whole number of seconds from the last one.
  One that is lost, doubled or out of place moves nothing.
- It also locks with up to two edges missing in a row, in a pattern or not. A
  correction lasts until the next edge, so while some are missing it is made
  smaller, and the lock takes up to two minutes. With three missing in a row
  now and then it locks, and loses the lock each time.
- After 3.5 seconds without an edge in the window it no longer calls itself
  locked, and holds the frequency it had.
- A pulse every two or three seconds looks like one with edges lost, and is
  not told apart from it.

While it is locked the daemon announces clockClass 13, "synchronised to an
application-specific source", and timeSource OTHER. Not clockClass 6: that
means a primary reference such as GPS, and a word clock gives frequency and a
boundary, never traceable absolute time. Unlocked it goes back to 248, also
while it holds the frequency it had: class 14 promises a holdover within a
specification, and the crystal of a NIC has none.

The flag ptpTimescale is always clear, as class 13 wants it (1588-2008
7.6.2.4): the time sent is a time of its own, not TAI. A slave follows it all
the same, and must not work out the time of day from it. The offset to UTC is
sent, not as valid.

## The Compute Module 5

What follows was read in the driver of the Raspberry Pi kernel
(`drivers/net/phy/bcm-phy-ptp.c`, 6.12 and 6.18) and in the register notes of
<https://github.com/jclark/bcm54210pe-ptp-re>. The daemon is written around it.

- There are two PTP clocks, the MAC's and the PHY's. The PHY's is the one that
  stamps the packets and has the input. The daemon opens the one that the
  kernel says stamps the packets, refuses another, and compares the first
  timestamp with it.
- The clock is behind a slow bus: a reading takes 2 ms, and a reading or a step
  can lose the edge that is waiting. The daemon reads it once, for its first
  timestamp, and otherwise touches it only right after an edge.
- A step lands up to 4.7 ms short. The daemon measures by how much, and allows
  for it the second time. The driver also drops the frequency correction with
  every step, so the daemon sets it again after each.
- The driver looks for an edge every quarter of a second. Edges come late, and
  some do not come.
- Turning the input on or off while edges arrive can hang the driver. If the
  pin already has the function the daemon only listens, and asks for edges if
  none has come in three seconds. It never turns the input off, not even when
  it ends.
- Without a carrier the clock stands still. Loss of carrier is loss of lock,
  nothing is sent, and when it returns the pulse is looked for from the start.
- The clock belongs to the interface only once it is up. Started earlier, the
  daemon ends with an error, and the unit starts it again.

**Slaves that send PTP 2.1 do not work with it.** The PHY recognises only PTP
2.0. Of any other version 2 event the driver removes eight octets as if they
were a timestamp, and the kernel drops what is left before any program can see
it. Such a slave gets the Sync, never an answer to its Delay_Req, and so never
the path delay. linuxptp 4 sends 2.1 unless it is told not to:

    ptp_minor_version 0

The daemon cannot tell who such a slave is. It counts the packets that this
machine has dropped for being cut short (`truncatedPackets` in the status
file), and warns once. Peer delay did not work with that driver until a fix of
December 2026, nor does PTP over IPv6; this daemon has neither.

A message is stamped some way from the connector, more on the way in than on
the way out. `--ingress-latency` and `--egress-latency` take that out as IEEE
1588-2008 7.3.4.2 says. The register notes measured 265 ns of ingress latency
that the driver does not compensate; the value has to be confirmed on the board
it is used on. The delay of the pulse input itself, some tens of nanoseconds,
is not compensated.

## What it says while it runs

One line a second, on stdout, which is the journal under systemd. A daemon
that only speaks when something is wrong cannot be told apart from a stopped
one.

    [ptpd] master     external  clockClass 13  announce 42  sync 336  delay_resp 12  no-followup 0  hw  offset +37 ns  drift -1240.5 ns/s  edges 42 (0 dropped, last 0.3 s ago)

The first word is what the port is doing: `nolink`, `listening`, `master` or
`passive`. The second is where the time is coming from:

- `internal` -- the NIC's own crystal, free-running. No reference configured.
- `waiting` -- a reference is configured and the clock is not following it:
  no edge has arrived yet, the servo has not settled, or the edges stopped.
- `external` -- locked to the pulse arriving on the PHC's input.

`no-followup` counts the Syncs that got no transmit timestamp, or did not go
out, and so were never followed up. It should stay at zero; a number that climbs
means the NIC is not returning stamps and the slaves are getting nothing to
correct against. Ten in a row end the mastership, and the line says `syncs
failing` until one goes out and gets its timestamp.

### The status file

`--status-file PATH` writes the same as JSON, for a program that watches it.
The file is written beside and renamed, so it is always whole, once a second
and at every change of state. Put it in `/run`, which is memory: on a disk the
daemon waits for each write, and sends nothing meanwhile.

```json
{
  "version": 1,
  "pid": 812,
  "counter": 4711,
  "monotonicMs": 123456789,
  "role": "master",
  "interface": "eth0",
  "link": true,
  "preset": "default",
  "profile": "aes67",
  "domain": 0,
  "priority1": 128,
  "clockClass": 13,
  "clock": "PHC /dev/ptp0",
  "timestamps": "hardware",
  "syncsFailing": false,
  "clockIdentity": "b8:27:eb:ff:fe:01:02:03",
  "grandmaster": {"identity": "b8:27:eb:ff:fe:01:02:03", "self": true, "priority1": 128, "clockClass": 13},
  "reference": {"state": "external", "locked": true, "offsetNs": 12, "driftNsps": -18000.1, "edges": 4711, "dropped": 0, "lastEdgeAgeMs": 412},
  "messages": {"announce": 4711, "sync": 37688, "delayResp": 9000, "syncWithoutFollowUp": 0, "malformed": 0, "requestsWithoutTimestamp": 0, "peerDelayRequests": 0, "truncatedPackets": 0}
}
```

- `counter` goes up with every write and `monotonicMs` is `CLOCK_MONOTONIC` at
  that moment. Older than three seconds means stopped or stuck.
- `role` is the first word of the log line, or `stopped`.
- `clockClass` is what an Announce says, or would say.
- `syncsFailing` is true from when ten Syncs in a row did not go out, or got no
  transmit timestamp, until one gets its timestamp, or the link has been down
  and up. It is why a main box may be `passive` under a worse one.
- `grandmaster` is who is in charge, and null while there is no telling.
- `lastEdgeAgeMs` is null until the first edge.
- `requestsWithoutTimestamp` and `truncatedPackets` going up mean slaves that
  send PTP 2.1. The second counts for the whole machine.

It ends with 0 when it is told to stop, 1 when it cannot run, and 2 for a
command line it does not understand. The reason is the last line on stderr.

## The numbers come from the shared table

The domain, the sdoId and the three intervals are not in this package. They are
`packages/aes67-profiles`, which the Teensy firmware and the macOS driver read
too, so what this announces and what they expect cannot drift apart. A preset
is one of those profiles and two numbers of this package:

| `--preset` | `--profile` | Sync | Announce | `--priority1` | `--lock-window` |
| --- | --- | --- | --- | --- | --- |
| `default` | `aes67` | 8 a second | 1 a second | 128 | 100 ns |
| `conservative` | `default1588` | 1 a second | every 2 s | 128 | 100 ns |
| `tight` | `aes67-tight` | 16 a second | 1 a second | 128 | 50 ns |
| `standby` | `aes67` | 8 a second | 1 a second | 200 | 100 ns |

`--profile`, `--priority1` and `--lock-window` win over the preset.

To change it while it runs, write one of the names into the file given with
`--preset-file` and send SIGHUP (`systemctl reload aes67-ptpd`). The lock and
the sequence numbers are kept. An empty file, or none, means `--preset`. A name
there is not, or a file that cannot be read, is refused in the log and changes
nothing: at the start that leaves `--preset`, so give a standby box its preset
on the command line too. The service has no more rights over files than any
user: the file has to be root's, or one that everybody may read.

## The other options

| Option | Meaning |
| --- | --- |
| `--interface NAME` | `eth0` unless given |
| `--priority2 N`, `--utc-offset N` | 128 and 37 unless given |
| `--reference`, `--reference-channel N`, `--reference-pin N` | 0 and 0 on the CM5 |
| `--phc /dev/ptpN` | only checked: it fails if that clock does not stamp the packets |
| `--tx-timeout-ms N` | 200 unless given |
| `--ingress-latency NS`, `--egress-latency NS` | 0 unless given |
| `--allow-software-timestamps` | when the hardware clock or its timestamps cannot be had, runs with the system's clock and the kernel's; for seeing traffic, not a way to run a grandmaster |
| `--verbose` | says each malformed message and each Sync without a stamp |

## Getting it onto the Pi without building it

Every push builds it on a native arm64 runner -- the Pi's own architecture, no
cross toolchain and no emulation -- inside Debian 12, so the binary starts on
both Raspberry Pi OS Bookworm and Trixie. Open the `linux-ptpd` workflow on
GitHub, take the newest green run, download the `aes67-ptpd-arm64` artifact,
and on the Pi:

    unzip aes67-ptpd-arm64.zip
    sudo dpkg -i aes67-ptpd-*.deb
    sudo systemctl enable --now aes67-ptpd

64-bit either way: there is no 32-bit build.

The package puts the binary in `/usr/local/bin` and the unit in
`/usr/local/lib/systemd/system`. Building it yourself is below, and is what to
do if you are changing anything.

## Building on the Pi

    sudo apt install build-essential cmake git uuid-dev
    git clone --recursive https://github.com/JaumeAP/AES67-macOS-Linux.git
    cd AES67-macOS-Linux/packages/aes67-linux-ptpd
    cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
    cmake --build build -j
    sudo cmake --install build

`cmake --install` puts the binary in `/usr/local/bin` and the unit in
`/usr/local/lib/systemd/system`.

## Running it

    sudo systemctl enable --now aes67-ptpd

Or by hand, which is what to do the first time:

    sudo ./build/aes67-ptpd --interface eth0 --verbose

Two privileges are needed and no others: `CAP_NET_ADMIN` to turn the NIC's
timestamping on through `SIOCSHWTSTAMP`, and `CAP_NET_BIND_SERVICE` for UDP 319
and 320. The unit in `systemd/` grants exactly those. It does not pass
`--reference`: add it, with the latencies, in a drop-in
(`systemctl edit aes67-ptpd`).

If the interface has no PTP hardware clock, or the kernel refuses to enable
stamping, the daemon stops and says so. Check what the interface offers before
blaming the daemon:

    ethtool -T eth0

## What is checked, and where

`scripts/gate.sh` builds the package and runs the suites that need no network,
on macOS and on Linux:

- `TestPtpWire`: the layout of the messages, offset by offset, against IEEE
  1588-2008 section 13. A wrong offset is invisible on the wire: a slave does
  not complain about a Follow_Up whose timestamp sits two octets late, it is
  simply wrong about the time.
- `TestReferenceLoop`: the clock against its pulse, with a simulated clock as
  slow and inexact as the CM5's (`Tests/support/SimulatedPhc.h`): lost, late,
  double and misplaced edges, wrong rates, steps, a carrier that goes.
- `TestGrandmaster`: what is sent, when and what is answered, on a simulated
  network (`Tests/support/FakeTransport.h`): late and missing timestamps, the
  election, the link, a change of preset.
- `TestStatusFile`, `TestOptions`, `TestReferenceMath`.
- `TestRavennaSlaveInterop`: the messages against the slave this daemon will
  often face, the RAVENNA ALSA kernel module, whose own `driver/PTP.c` is
  compiled into the test. It comes with `external/aes67-linux-daemon`. That
  slave drops every Sync that is not of the master it elected, ignores another
  domain, and loses its lock when Sync numbers arrive more than four apart.

`sudo scripts/network-tests.py BUILD_FOLDER` runs the daemon itself on Linux,
in network namespaces with software timestamps: linuxptp's `ptp4l` as its
slave and as a better and a worse master, a network that loses, delays and
reorders, the interface and the cable down and up, also behind a switch with
IGMP snooping, a standby that takes over and gives back, from a silent box and
from one without transmit timestamps, the presets, and with `--soak SECONDS` a
long run that watches the memory and every Announce. The `linux-ptpd` workflow
runs it, without the long run.

What no test here shows, because it takes the board: hardware timestamps, the
real shortfall of a step and that it drops the frequency, that the input does
not hang, what the clock does when the carrier goes, that PTP 2.1 requests are
lost as described, and the latencies. It has not run on a Compute Module 5 yet,
and this README will say so until it has.
