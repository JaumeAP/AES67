# Deferred findings

Faults that are known, understood and not fixed yet. Each entry says what
happens, why, and what the fix would be. Remove an entry with the change that
fixes it.

## Streams and clocks

- **Sending is paced by the host clock.** `RTPTransmitter` counts packet times
  on the host's steady clock and only its timestamp follows PTP. With the host
  50 ppm off the master and packets of 1 ms, the two are three packets apart
  after a minute, and `SenderTimestamp` then moves the timestamp in one step:
  about once a minute, for as long as the stream lasts. The packets have to be
  paced from PTP. `PacketPacer` looks made for it, but it corrects the rate and
  never the phase, so what has already been lost would stay lost.

- **A master on the PTP timescale never locks.** `PTPSlave` compares the
  master's time with `CLOCK_REALTIME`, which is UTC, and asks for a difference
  under 10 ms. The PTP timescale is TAI (IEEE 1588-2008 sec 7.2), 37 seconds
  away, so the clock of such a master is followed and never called locked, and
  the streams that name it keep the system's time. `currentUtcOffset`, which
  the Announce message carries for this, is not read, and `PTPMaster` sends UTC
  in its place. The slave has to take the offset into account and give TAI to
  the streams, and the master has to send TAI and announce the offset.

- **A sender and a reader on different clocks end in a gap or a cut.** Nothing
  resamples, so what the two differ by collects in the device's ring until it
  runs out or is full. `RingGuard` then puts it back in the middle, once. With
  the default ring of 2048 frames and a device reading 512 at a time that is
  768 frames each way: at 48 kHz and 100 ppm, one interruption of 16 ms every
  160 seconds. The device's zero timestamps do not follow PTP: they are the
  default ones of libASPL, counted from `mach_absolute_time()`. The cure is
  either a device clock that follows PTP (`GetZeroTimeStampImpl`), which is
  enough when the sender follows the same master, or a resampler.

- **Moved to another group by address alone, a sink can be taken back.** An
  IS-05 patch with a `multicast_ip` and no transport file does not say who
  sends there, so the sink keeps the origin of the sender it left. If that
  sender announces itself with SAP, its next announcement points the sink at
  the old group again. The sink has to forget its origin, and what depends on
  it has to do without one.
## A receive stream saved from the second leg of a redundant pair stops following its source

**Where:** `StreamManager::evaluateSinkFollow`
(`packages/aes67-macos-driver/NetworkEngine/StreamManager.h`).

**What happens:** a description with two redundant legs (RFC 7104,
`a=group:DUP`) has two audio media, often with a source of their own each. The
parser used to end up with the port and the source of the last one; it now
describes the first one that can be opened. A receive stream that was saved from
such a description before that change holds the last leg's port and source. When
the sender announces the session again, the two sources differ, and
`evaluateSinkFollow` answers `NotBound`. The stream keeps receiving the leg it
was saved with, but it no longer follows a change of address, port or format,
and nothing says so.

**Until it is fixed:** remove the stream and add it again.

**Suggested fix:** when the session name and the `o=` address match, compare the
saved stream with the other audio media of the announcement too. If one of them
is the saved one, treat the stream as bound and rewrite its saved transport.
