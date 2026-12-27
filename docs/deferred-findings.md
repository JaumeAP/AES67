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

- **Two sinks of one name are one receiver to a controller.** The NMOS id of a
  receive stream is made from its name (`AES67Device.cpp:998` and `1042`, in
  `packages/aes67-macos-driver/Driver`), so two called "Mix" are listed with
  the same id and a patch reaches the first. The other can be moved only from
  the device itself. The id has to come from the stream's own, which is saved
  with it; ids that controllers already hold for existing streams change once.

- **Saving loses the streams that were not loaded.**
  `StreamManager::loadSavedStreams` (`StreamManager.cpp:1337`, in
  `packages/aes67-macos-driver/NetworkEngine`) passes over a stream that is
  disabled or that it cannot use, and `saveAllStreamsInternal` (`1460`) writes
  only the ones that run, so the next save removes it from the file. What was
  not loaded has to be kept and written back.

- **`AES67_CONFIG_PATH` is not used while its file does not exist.** When it
  names a file still to be made and another settings file exists in one of the
  usual places, `StreamConfigManager` (`StreamConfig.cpp:44` and `98`, in
  `packages/aes67-core/NetworkEngine`) reads that one and saves over it. The
  variable has to be asked first and settle the matter when it is set. Until
  then a test that saves has to make its file first, as
  `Tests/support/ConfigFile.h` does.

## Code to tidy

- **Which source a moved receiver hears is decided in several places.**
  `resolveAutoLeg`, `legOf` and `followSdpToLeg`
  (`packages/aes67-ravenna/Ravenna/ConnectionApi.cpp:110`, `130` and `169`) and
  `patchAddresses`
  (`packages/aes67-macos-driver/NetworkEngine/Discovery/ConnectionAPIServer.cpp:257`)
  each say it: the one named, or any source on a new group, or the file's own.
  They agree today. One function of `SDPSession` that takes the group and the
  source, each if it was given, can serve the four.

- **`ConnectionAPIServer::parsePatch` has no caller in the driver.** Only
  `TestConnectionAPI.cpp` and `Tests/fuzz/FuzzDriverParsers.cpp:75` call it
  (`ConnectionAPIServer.cpp:211`); requests are read by `ConnectionApi`. Remove
  it with its field readers and its tests, and give the fuzz harness
  `ConnectionApi::handle` to feed.

- **The receiver expands its channel list twice.** `prepareRings` lists the
  device channels it writes and `mapChannelsToDevice` works them out again from
  the mapping for each packet, with bounds checks of its own
  (`packages/aes67-macos-driver/NetworkEngine/RTP/RTPReceiver.cpp:581` and
  `621`). Let the first keep pairs of stream and device channel, in stream
  order, and the second go through them.
