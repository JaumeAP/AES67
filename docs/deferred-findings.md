# Deferred findings

Faults that are known, understood and not fixed yet. Each entry says what
happens, why, and what the fix would be. Remove an entry with the change that
fixes it.

## Streams and clocks

- **A stream added in the Manager never reaches the driver.**
  `DriverManager.addStream` writes its list to
  `~/Library/Application Support/AES67Driver/config.json`, and nothing in the
  driver reads that file. The driver restores its streams from `streams.json`
  and takes new ones over IS-05 only. So Add, an import and a dropped file show
  a stream that nobody receives, and removing one or changing its channels does
  nothing either. The Manager has to ask the driver, as a controller does over
  IS-05, and show the streams that the driver has.

- **Sending is paced by the host clock.** `RTPTransmitter` counts packet times
  on the host's steady clock and only its timestamp follows PTP. With the host
  50 ppm off the master and packets of 1 ms, the two are three packets apart
  after a minute, and `SenderTimestamp` then moves the timestamp in one step:
  about once a minute, for as long as the stream lasts. The PTP clock runs by
  default, so every sender with a grandmaster on its network does this. The
  packets have to be paced from PTP. `PacketPacer` looks made for it, but it corrects the rate and
  never the phase, so what has already been lost would stay lost.

- **A Mac that is the grandmaster does not name itself.** What it sends has no
  `a=ts-refclk` then (`StreamClocks::followed`), and a receiver cannot tell
  which clock the stream is on. The diagnostics carry a text in place of its
  identity (`PTPArbitrator::updateDiagnostics`). It may name itself only while
  its senders count by the time it serves, which is not so with an audio device
  as the clock source: a sender without a lock counts by the Mac's own clock.

- **A new grandmaster is announced up to 30 seconds late.** `SAPAnnouncer` asks
  for the sessions once every 30 seconds. The Linux service starts a new
  announcer at the change, and so says it at once.

- **The PTP clock may listen on another interface than the streams.** With no
  interface configured, `NetworkInterfaceDetection::preferredPTPInterface`
  chooses by name, and a link-local address counts only when there is no other.
  A Mac with its office network on `en0` and the audio on `en7` can so listen on
  `en0`: that start succeeds, nothing tries `en7`, and there is no lock, or one
  to another network's clock. The clock of a domain has to use the interface of
  that domain's streams.

- **A sender and a reader on different clocks end in a gap or a cut.** Nothing
  resamples, so what the two differ by collects in the device's ring until it
  runs out or is full. `RingGuard` then puts it back in the middle, once. It
  uses 2048 frames of the ring for a device reading 512 at a time, which is
  768 frames each way: at 48 kHz and 100 ppm, one interruption of 16 ms every
  160 seconds. Reads of 1024 cost 11 ms every 107 seconds, and reads of 2048
  cost 21 ms every 213. The device's zero timestamps do not follow PTP: they are the
  default ones of libASPL, counted from `mach_absolute_time()`. The cure is
  either a device clock that follows PTP (`GetZeroTimeStampImpl`), which is
  enough when the sender follows the same master, or a resampler.

- **The rings do not hold every block size.** The input ring holds two reads of
  4096 frames (`AES67Device::kInputRingFrames`); a client that reads more at a
  time loses audio again. The output ring still holds 2048 frames
  (`AES67Device.cpp`, `CalculateRingBufferSize`), so a client that writes 2048
  at a time finds room for all of it only when the transmitters have emptied
  the ring, and what does not fit is dropped. How much that is has not been
  measured. The output ring needs two writes too, and something that keeps the
  transmitters from letting it fill, since what waits there is latency.

- **The first audio of a session is the oldest that waits.** While nobody reads,
  `RingGuard` lets 2048 frames collect in the ring and leaves out what comes
  after, so a device that begins to read late plays up to 42 ms of old audio at
  48 kHz before the stream's present. It is worse after one read that empties
  the full ring and then a pause: the guard has forgotten how much is read at a
  time and uses the whole ring, so 8160 frames collect, 170 ms. Throwing it away belongs to the reader,
  since a ring's writer cannot take back what it wrote, and
  `AES67IOHandler::processInput` cannot do it channel by channel: it reads while
  a packet is being written, so two channels of one stream can hold a packet
  more and a packet less, and keeping the newest frames of each would leave them
  that far apart from then on. It needs one number for all the channels of a
  stream, which the receiver knows and the device does not.

- **Moved to another group or port by the parameters alone, a sink can be taken
  back.** An IS-05 patch with a `multicast_ip` or a `destination_port` and no
  transport file does not say who sends there, so the sink keeps the origin of
  the sender it left. What that sender repeats over SAP changes nothing, but
  when it announces something new, or is heard again after its time was over,
  the sink goes back to it. The sink has to forget its origin, and what depends
  on it has to do without one.

- **Nobody outside the driver is told what a stream is doing.** Whether it
  waits for a lock or could not start is in `StreamInfo::state`, and which saved
  ones were not loaded, and why, in `getUnloadedStreams`; no property publishes
  either. So a user cannot see them, nor remove one that was not loaded but by
  editing the file. An entry with no id cannot be removed any other way at all:
  `removeStream` takes an id.

- **A stream that could not start is silent until the audio restarts.** When its
  clock locks (`StreamManager::startLockedStreams`) or the audio starts
  (`setIOActive`) and it cannot have its socket, its state is `Failed` and nobody
  tries again before the next `setIOActive`. `setIOActive` does not raise the
  status callback either, for any change of state.

- **A move that was refused is not tried again until the session says something
  new.** When `canCarry` refuses the new description of a followed sink, or its
  new receiver does not start, `StreamManager` goes on with the old one and keeps
  only the reason, `refusedMove`. A repeat of the announcement does not reach it,
  so the sink stays where its sender no longer is, also after what was in the way
  on this side is gone: a route, a clock, channels in use. The description that
  was refused has to be kept, and tried again when one of those changes; not at
  every repeat, since each try stops the old receiver for a moment and
  `NetworkUtils::hasMulticastRoute` runs `netstat` in a shell with
  `streamsMutex_` held.

- **Channels that are level can be corrected.** `RingsInStep` takes a difference
  that stays 5 ms for a real one. When a packet is a whole number of Core Audio
  blocks and the two clocks are nearly in phase, every look can fall in the
  middle of the writing of a block, and the correction puts the channels out of
  step: up to 564 ms in a simulation with packets of 192 frames, blocks of 64
  and a block that takes 8 us to write; none with packets of 48 and blocks of
  64, 128 or 512. With packets of 5 ms or more two looks are enough. The writer
  has to publish a counter that is odd while it writes, and the rings be
  compared only when it is even and has not changed.

- **What protects a settings file written over has gaps.** It matters only in a
  folder that takes no new file.
  - coreaudiod runs as `_coreaudiod`, whose home is `/var/empty`, so there the
    installed driver can make neither the `.whole` copy nor the copies of a
    damaged file. A second place that this user can write is missing.
  - After a write that was cut short, the next save puts its text in `.whole`
    before the file is complete again. A second crash at that moment loses the
    list. The file has to be completed first. The same holds for the old text
    put back after a write that failed.
  - A path of about 220 characters or more makes a name too long for the file
    system, and no copy can be made. The end of the path and a hash of the whole
    would do.
  - When the old text cannot be put back, the log says it may be lost, also when
    it is whole in the copy; and a copy that cannot be removed is not logged.

## Code to tidy

- **Small ones in the saving, the rings and the repeating task.**
  `StreamConfigManager::backUpIfOwed` writes files inside the predicate of a
  `none_of`: a plain loop is clearer. `RingsInStep::isTheSameFor` reads as a
  question and changes state. `RepeatingTask` has two waits and a `later_` flag
  where one point in time would do, so `wakeLater()` called while the task runs
  waits twice; and a task that throws is logged without its reason.

- **Which source a moved receiver hears is decided in several places.**
  `resolveAutoLeg`, `legOf`, `activateReceiver` and `followSdpToLeg`
  (`ConnectionApi.cpp`) and `patchAddresses` (`ConnectionAPIServer.cpp`) each
  say it: the one named, or any source on a new group, or the file's own. They
  agree today but for a file with no `o=` line: `patchAddresses` fills the origin
  in before it calls `SDPSession::sameSourceAs` and `activateReceiver` does not,
  so the answer to "auto" can name a source that the driver has let go of. The
  comparison itself has to take a missing origin for the other's. `sourceSaid` in `activateReceiver` and `SDPSession::sourceChosen`
  are also one fact, that a controller named the source, worked out once on each
  side. And a patch gives one of four answers (this source, any, "auto", nothing
  said) in two fields, `ConnectionPatch::sourceAddress` and `sourceAuto`, which
  can contradict each other; one type with the four is enough. One function of
  `SDPSession` that takes the group and that answer can serve them all and set
  the mark.

- **"auto" with a sender's file that names the source already chosen drops the
  filter.** `SDPSession::sameSourceAs` cannot tell that file from the one this
  receiver listed with the choice in it, so the source goes with the choice and
  the receiver takes any until the sender is next announced. The filters the
  sender gave have to be kept next to the choice, and put back when it is let go.

- **Small ones about the chosen source.** `SDPSession::sameSourceAs` says "the
  same sender" and compares only its address and filters, so two streams of one
  device without filters are equal. `activateReceiver` parses an empty transport
  file and logs it as refused. `isAuto` is written out again as `picksItself` and
  in `legOntoPatch`. Two comments of `RingGuard` (two reads in a row, and what
  its largest pair holds) are looser than the code.

- **A media's own lines replace the session's by two helpers with a flag each.**
  `replaceSessionClock` and `replaceSessionFilters` (`SDPParser.cpp`) do the same
  for `a=ts-refclk` and `a=source-filter`, and `readLines` keeps for each whether
  the first has been seen. `splitSections` already has the lines of the session
  and of the media apart: leave out the session's there when the media has one
  of its own, and neither helper nor flag is needed.

- **A saved stream that was not loaded is parsed again.** `UnloadedStream` keeps
  the text of its entry and drops what was parsed from it, and `addNew` parses
  the text to see whether the stream it adds is that one. Keep the parsed entry.

- **`StreamConfig.h` declares what nobody uses.** `loadConfig`, `fromJSON` and
  the helper `readable` have callers in tests only, and `saveStream` and
  `removeStream` are declared and not defined.

- **`ManagedStream` copies the saved configuration field by field.**
  What is not copied is lost at the next save: the
  `description` becomes the session's `i=` line, `createdTimestamp` becomes the
  time of the save, and `sourcePort` has no field in the file, so a flow that is
  told by its source port comes back without it. Let `ManagedStream` hold the
  `PersistedStreamConfig` itself, and give that a `sourcePort`.

- **A description is turned into a `StreamInfo` in two places.** `describe`
  (`StreamManager.cpp`) and `SDPParser::toStreamInfo`, which only tests call.
  Keep the core's, with what the other one fills, and call it from the
  manager.

- **`sessionName` is the sender's name or the sink's.** In a description that
  was announced or sent by a controller it is the sender's; in a stream that
  `StreamManager` holds it is the sink's, and `senderName` has the sender's when
  the two differ. `nameOfSender` (`SinkFollow.h`) tells them apart, and who
  forgets to ask matches the wrong one. Let the sink's name be a field of
  `ManagedStream` and of the saved file, and the session's always the sender's.

- **`Service` keeps the rings of the audio engines.** In `aes67-linux-audio` it
  makes both sets of rings, hands them to the engines and to the streams, and
  has to outlive both. Let each engine own its set and give out what is free.

- **Two things of `aes67-linux-audio` are in the shared code already.**
  `systemNanoseconds` (`PtpStreamClock.cpp`) is `ptpSystemTimeNs` (`PTPTime.h`)
  with a sign, and the FNV hash of `SenderStream.cpp` is also in
  `SAPAnnouncer.cpp`. One of each is enough.

- **`AlsaPcm::read` and `AlsaPcm::write` are the same loop twice.** Only the
  call to ALSA and the side the conversion is on differ. One function that
  takes the call can hold the waiting and the recovery.

- **The Manager does not read `a=ptp-domain`.** `SDPClock.swift` takes the
  domain from `a=ts-refclk:ptp=...` first, the last number of the media's own
  reference clock or else the session's, and otherwise from the last
  `a=clock-domain:PTPv2 <n>`. An import of a description that carries only
  `a=ptp-domain:N` lands on domain 0, as the shared fixture
  `packages/aes67-core/Tests/fixtures/sdp-clock-domain.txt` expects at line 13.
  This is the owner's decision (documented, not warned).

- **The Manager's SDP grammar is still a hand copy.** `SDPLines.swift` takes
  the stream's audio media by the driver's rule (`SDPParser::chooseMedia`), but
  that rule is written out again by hand, and `SDPLinesTests.swift` repeats the
  core's refuse and accept cases as literal strings (lines 37-54). The shared
  fixture `packages/aes67-core/Tests/fixtures/sdp-clock-domain.txt` is read by
  both sides, but it covers only clock domains. Add an accept/refuse corpus that
  both sides read.

## Two parts of the standards that are not implemented

- **mDNS conflict defence (RFC 6762 sec 9).** `MdnsResponder`
  (`packages/aes67-ravenna/Ravenna/`) neither probes for its names nor answers
  a conflict, by choice (see `MdnsResponder.h`). Two devices with one name
  both answer for it, and a browser may show either.
- **Redundant legs (SMPTE ST 2022-7).** A stream is sent on one network, and of
  a description with two legs (`a=group:DUP`) the first one is received. When
  that network fails the audio stops, though the other leg goes on.

## Smaller ones

- `packages/aes67-macos-driver/Tests/TestWaitingStreams.cpp`: `senderCase` takes `last` and returns a bool that means three things (not quiet, not started, done), so the retry reads its own flag. An enum with the three outcomes would name them.
- `packages/aes67-macos-driver/Tests/TestWaitingStreams.cpp`: on the last try the three conditions of `senderCase` (quiet before the lock, started after it, the port held) are separate CHECKs, but a retry logs only that the sender was not quiet or not started, not which condition failed.
- `packages/aes67-core/Tests/TestPTPMasterSettings.cpp`: cleanup is manual and inconsistent. `removeEntry` runs at the end of each test, one test uses `remove_all`, `~TempConfig` removes only the file, and `makeEntry` calls `create_directory` and `create_symlink` without an error code, so a throw skips cleanup. One cleanup path in `~TempConfig` would hold it.
- `packages/aes67-profiles/Profiles/ConfigPaths.cpp`: `findExistingConfig` takes a regular file before any other entry on the search path. A directory or a dangling link at `AES67_PTP_MASTER_CONFIG_PATH` is then skipped when a regular file exists under HOME, and that file decides the setting. Return the first existing entry in search order, regular or not, and let `load()` read it as off.
- `packages/aes67-core/NetworkEngine/PTP/PTPMasterSettings.cpp`: `replaceNonRegularEntry` treats a symlink whose target cannot be reached (an unmounted volume, EACCES) as dangling, and the rename then replaces the link. Only a target whose parent directory exists should count as dangling.
- `packages/aes67-core/NetworkEngine/TextStore.cpp`: `TextFile::write` writes a temporary file, reads it back, and renames it, with fsync of the folder; `replaceNonRegularEntry` (PTPMasterSettings.cpp) writes a temporary file and renames it, with no read-back and no fsync. `TextFile::write` also resolves a link and writes through its target, while the PTP path replaces a dangling link, so one shared helper would change the link policy of one of them. Decide the shared policy first, then share the write.
- `packages/aes67-core/NetworkEngine/PTP/PTPMasterSettings.cpp`: `replaceNonRegularEntry` opens `<settings>.tmp` with a plain `ofstream`, so a FIFO at that name blocks `save()` on the dangling-link and empty-directory path. Open it with `O_CREAT|O_EXCL|O_NOFOLLOW` under a unique name, or refuse a non-regular temp path before opening.
- `packages/aes67-core/NetworkEngine/PTP/PTPMasterSettings.cpp`: `replaceNonRegularEntry` reuses one `statusError` for the `exists()` call, and has the same cleanup-and-fail block twice. Its two booleans (`danglingLink`, `emptyDirectory`) also drive a directory removal in the middle of the flow; one classification enum would name the cases.
- `packages/aes67-core/NetworkEngine/PTP/PTPMasterSettings.cpp`: `replaceNonRegularEntry` opens `<settings>.tmp` with a plain `ofstream`, so a pre-existing `.tmp` is truncated, and a symlink there is written through, on the replace path. Create the file with `O_EXCL` under a unique name.
- `packages/aes67-core/NetworkEngine/PTP/PTPMasterSettings.cpp`: `danglingLink` is `!exists()`, which is also true for a stat error such as EACCES or a symlink loop, so a valid link is replaced. Only `no_such_file_or_directory` should count as dangling.
- `packages/aes67-core/NetworkEngine/PTP/PTPMasterSettings.cpp`: an empty directory is removed before the rename; if the rename fails, the entry is gone and `load()` reads PTP on. Recreate the directory on a rename failure.
- `packages/aes67-core/NetworkEngine/PTP/PTPMasterSettings.cpp`: a `symlink_status` error (EACCES) reads as no entry, so an unreadable override path is skipped and `load()` reads PTP on. An error other than `not_found` should count as an entry.
- `packages/aes67-core/Tests/TestPTPMasterSettings.cpp`: the HOME test of a directory on the search path leaves HOME as "" when it was unset. There are no tests for a write failure, a leftover `.tmp` on refusal, or an uninspectable entry.
- `packages/aes67-core/Tests/TestPTPMasterSettings.cpp`: the HOME test repeats the `TMPDIR` expression of `TempConfig`, restores HOME to an empty string when it was unset, and returns silently when a system settings file exists, so on such a machine it checks nothing. One temp-directory helper, `unsetenv` when HOME was unset, and a setup that does not depend on the machine would fix it.
- `packages/aes67-macos-driver/Tests/TestWaitingStreams.cpp`: a quiet sender that never starts waits 5 s on each of three tries, so each `audioFirst` value takes about 15 s and the case about 30 s, against the 60 s `TIMEOUT` of the whole binary. A shorter wait on the tries that are not last, or a longer timeout for this binary, would keep a defect from timing out.
- `packages/aes67-macos-driver/Tests/TestWaitingStreams.cpp`: a try of the sender case that is dropped (the sender did not start after the lock) is logged to stderr only, so a sender that stalls on the first tries and starts on the last passes. Counting the dropped tries and failing on any of them would bring back the flake the retry removes.
- `packages/aes67-macos-driver/Tests/support/PortHolder.h`: `isTaken` is `!holds()`, so a failed probe (`socket()` or the fd limit) reads as a port taken, and the test blames the sender for an early bind. `PortHolder` should report the errno, and the case should fail naming the probe error.
- `packages/aes67-macos-driver/Tests/TestWaitingStreams.cpp`: a program that binds a random port in the 200 ms window before the lock fails the pre-lock check as if the sender had bound early. The check should report a holder distinctly from a sender bind.
- `packages/aes67-macos-driver/Tests/TestWaitingStreams.cpp`: a program that takes the sender's port in the 200 ms before the lock fails the case on every try, since only the bind after the lock is retried. Accepted: a foreign holder there is rare, and the check cannot tell it from a sender that binds early.
- The first steps of the Manager (`QuickStartView.swift`) search for streams and
  never find any: `discoveredStreams` is only ever emptied, so the list, its row
  and `addDiscoveredStream` cannot be reached. Show the sessions that the driver
  has heard, as `DiscoveredSessionsView` does, or take that tab out.
- `SDPLinesTests.swift` repeats by hand the cases of `TestSDPStandards.cpp` on
  which audio is chosen. One file of cases that both suites read would keep the
  two readers together.
- `SDPImport.swift` adds a session without a description as L24, 48 kHz and 2
  channels. The one way there is a description that is not UTF-8:
  `SetCFString` in `AES67Device.cpp` leaves it out. Refuse an empty one, and
  give the text to the Manager whatever its encoding.
- `SDPParser.cpp`: `readSections` gives its error through a parameter that
  `parseReadable` throws away, and `SAPListener.cpp` reads a refused description
  twice. One result with the session and the refusal would do.
- The `generate*` helpers are declared in `SDPParser.h` though only
  `SDPWriter.cpp` uses them, and nothing in production reads the path that
  `RTSPClient::parseURL` returns.
- `TestStreams.cpp` of `aes67-linux-audio` writes the loop of packets and
  periods out in almost every case, and `TestDebugLog.cpp` and
  `TestRTPReceiver.cpp` each catch stderr by hand. A helper for each does.
- The deadline of an HTTP or RTSP exchange does not bound the lookup of a host
  name: `getaddrinfo()` takes no time limit, so a DNS server that does not
  answer holds the caller for as long as the resolver is set to try.
- `NetworkUtils::joinMulticastGroup` and `leaveMulticastGroup` are called by
  tests only.
- Text from the network reaches the log as it came: the host of a registry found
  over mDNS, in `AES67Device.cpp`, and the name of a transfer coding, through the
  error of `HTTPClient`. Either can hold line feeds and terminal escapes. The
  rule of `printable()` in `SDPParser.cpp` does, from a header they share.
- Two comments of `SAPSessionList.h` speak of a session id of 0 where no `o=`
  line counts too.
- The three optionals of `PlaybackStream` and of `CaptureStream` that are set
  together could be one struct.
- `SessionDirectory` and `SAPSessionList` each have the ageing of a list written
  out: what expires, how many it holds and which goes first.
- `OwnMulticastOnly.h` has socket code in `aes67-core`, a folder free of
  platform code, as an exemption by name in its check.
- `RTSPServer` and `RtspServer` each have the loop that reads a request within its
  time written out, as `receiveRequest()` has it for HTTP. One would do for all.
- `SapPacket.h` of the driver's tests and `TestSessionBook.cpp` each write a SAP
  packet by hand to announce something over the loopback.
- `SessionOrigin` and `sameOrigin` are two forms of one rule: whose session an
  announcement is about.
- `SAPAnnouncement::isRepeat` has a second meaning in the listed copies, heard
  more than once, which nobody reads there but the list itself. Nor are
  `isOvertaken` and `isReplaced` anybody else's: all three are notes of
  `SAPSessionList` on the public type of a packet, and belong in an entry of its
  own.
- `ConnectionAPIServer::serve` and `HttpServer` still write the same exchange:
  receive, refuse, parse, OPTIONS, the handler, send, finish.
- Three cases about what `SAPSessionList` keeps are still in
  `TestSAPListener.cpp`, whose `buildSAP` builds a packet as `SapPacket.h` does.

## PTP

### PTP is on by default without a hardware check of the network path

**Where:** `PTPMasterSettings` (`packages/aes67-core/NetworkEngine/PTP/PTPMasterSettings.h`)
and `PTPClockManager` in `packages/aes67-macos-driver`.

**What happens:** `ptpEnabled` defaults to true, so every installation starts the
PTP slave on ports 319 and 320 and follows a grandmaster on its network. The
slave has locked to `ptp4l` but never to a hardware grandmaster, so this path is
unverified on real gear. An unreadable settings file turns PTP off. A sender
that starts in doubt can start on the system clock (see below).

**Pending:** a run against a hardware grandmaster on a real AES67 network, with
the lock and the RTP timestamps checked, before this default is called verified.

**Suggested fix:** none in code; the hardware check decides whether the default stays.

### The table of foreign masters is handed its timing at every Announce

**Where:** `PTPForeignMasterTable::record`
(`packages/aes67-core/NetworkEngine/PTP/PTPForeignMasterTable.h`).

**What happens:** the slave and the master pass the receipt timeout multiplier
with each Announce, though it is fixed for as long as the port runs, and the
other rules of time (four intervals to qualify, the margin for the second
Announce) are constants inside the table. Nothing behaves wrongly, but the
rules are in two places and a caller could change one halfway.

**Suggested fix:** a struct with all the timing rules, given to the table's
constructor. `record` keeps the announced interval, which is the only one that
changes.

### ThreadSanitizer reports races on `std::cout` in three PTP suites

**Where:** `TestPTPLoopback.cpp`, `TestPTPClock.cpp` and
`TestPTPDInterface.cpp`, and the log lines of `PTPSlave.cpp` and
`PTPDInterface.cpp`, in `packages/aes67-macos-driver`.

**What happens:** the test prints from its main thread while the slave's
receive thread logs the master it follows, with `std::hex` and `std::dec`, and
that it has locked; and `PTPDInterface` starts and stops the slave, which logs
that too, from the thread that looks for the daemon. The stream's formatting
state is shared and has no lock, so ThreadSanitizer reports a few races in each,
by how the threads fall. All are on
`std::cout` and none on the engine's data; at worst a number is printed in the
wrong base. Until it is settled the driver's `gate.sh --tsan` fails, on
`PTPClock` and on `PTPDInterface`.

**Suggested fix:** log through one place that takes a finished line, or build
the line in a local stream and write it in one go.

### What the diagnostics say of a master is incomplete

**Where:** `PTPArbitrator::updateDiagnostics`, `PTPDInterface::clearLock`
(`packages/aes67-macos-driver/NetworkEngine/PTP/`), `GetPTPDiagnosticsProperty`
(`Driver/AES67Device.cpp`) and `Shared/CustomProperties.h`.

**What happens:**

1. The count of malformed messages stays in the struct. The property the driver
   exports has no key for it, the arbitrator does not take it from the master
   while that is the role, and the Linux daemon prints it only when verbose. A
   master whose messages are all malformed still looks like silence.
2. A Mac that becomes grandmaster shows clock class 255 and accuracy 0xFE, what
   the slave left when it stopped, while its Announce says 248.
3. The constructor, the struct and `PTPClock` start from class 248 and
   `clearLock` writes 255. While the daemon is the source, and only then,
   `isConnected` can be true with no master to name: it says that the daemon
   answers. That lasts for the five seconds that one with no lock is given, or
   for as long as the slave of the driver cannot start.

**Suggested fix:** export the count, and fill it, the class and the accuracy
from the master in that role. Call `clearLock` wherever the state starts anew.

### What the slave knows of its parent is loose members

**Where:** `PTPSlave::forgetParent`
(`packages/aes67-macos-driver/NetworkEngine/PTP/PTPSlave.cpp`).

**What happens:** the advertised intervals and the drift are separate members,
and forgetting the parent means clearing each by hand. The exchanges in flight
(`PTPDelayExchange`), the path delay's filter (`PTPPathDelayFilter`) and the
offset's filter and lock (`PTPOffsetTracker`) are values of `aes67-core`. One
added later and not cleared there carries over from a master to the next, which
is a fault this class has had.

**Suggested fix:** hold what is left as one value that is replaced whole.

### On a Mac a sender that starts in doubt starts on the system's clock

**Where:** `PTPClock::getLockedTime` and its caller in `StreamManager`
(`packages/aes67-macos-driver/NetworkEngine`), with `SenderTimestamp`.

**What happens:** while the offset is in doubt the transmitter is told what it
is told without a lock. One that is running keeps its count. One that starts in
those moments, from the third Sync after a clock was set to the eighth, or from
the first when they are 200 ms apart or more, begins on the system's clock and
is corrected once the doubt ends, so its RTP timestamp moves once. The Linux
daemon waits.

**Suggested fix:** let the transmitter tell a doubt from no lock, and wait for
the doubt to end before its first packet.

### Review of the PTP-on-by-default branch, left for later

- `PTPClockManager::recordMediaClockReference` (`PTPClock.h`, `PTPClock.cpp`)
  has no caller in `packages/`. It was dead before the role went into it; the
  role parameter is the only thing the branch added. Delete it with the dead
  path it serves, or give it a caller.
- A profile switched to ForcedSlave in a running driver does not re-apply the
  role to a clock that already runs, so the clock stays master-capable until
  Core Audio restarts. The Manager discloses this. Stop or re-apply the clocks
  whose role changed, or keep the disclosure as accepted.
- `NMOSRegistrationClient.cpp` reports the IS-04 clock as "internal", though PTP
  is on by default and sender RTP follows the PTP clock. Report "ptp" when the
  domain's clock runs and is locked, or correct the comment.
- `DriverManager+PTP.swift` (`ptpEnabledWhenUnparsed`) scans the settings file
  with a regex, a second reader of the driver's JSON format. One explicit load
  result (missing, unreadable, parsed) at the parse site would replace it.
- `withPTPRoleConstraint` is a pure function over `PTPMasterSettings`, but lives
  in `PTPClock.cpp`; it belongs beside `PTPMasterSettings`.
- `PTPClock.h` and `StreamClocks.h` include all of `CompatibilityProfile.h` for
  the `PTPRoleConstraint` enum; a small header would do.
- `StreamManager.cpp` calls `CompatibilityProfile::forKind(profileKind_.load(...))`
  in three places; one private accessor would hold it.
- `DriverManager.swift` needs the compatibility profile loaded before
  `loadPTPMasterSettings()`, and only the order of `init` holds that. The role
  should be passed to `loadPTPMasterSettings(role:)`, or a test should pin the order.
- `packages/aes67-macos-manager/Models/DriverManager+PTP.swift`: the other keys of the settings file are read by JSON parsing while `ptpEnabled` is read from the text by regex, as the driver reads all of them; one explicit load result (missing, unreadable, parsed) read by every key would make the two agree.
- `packages/aes67-macos-manager/Models/DriverManager+PTP.swift`: `ptpEnabledNamed` and `ptpEnabled` are set in two branches of `loadPTPMasterSettings`; computing them once before the guard would leave one assignment.
- `packages/aes67-macos-driver/NetworkEngine/PTP/StreamClocks.h`: `followed()` is a const getter that writes the grandmaster state under a mutable map, so the class carries state where its header says it has none. Moving the update to the PTP poll path needs `StreamManager::getTransmitSessions()` to be non-const, with its seven callers in `AES67Device.cpp`.
- `packages/aes67-macos-driver/NetworkEngine/PTP/StreamClocks.h`: the date of a grandmaster change is read from the wall clock, which can step back between runs and lower an announced version. The last date should be kept across runs and each new one taken as the larger of the stored date plus one and the clock.
- `packages/aes67-macos-driver/NetworkEngine/PTP/StreamClocks.h`: `followed()` seeds the entry and dates the change in its own body; a private `entryOf(domain)` helper would hold the seeding. `systemSeconds` is a generic helper in a PTP header; it belongs in an anonymous namespace or a shared time helper.
- `packages/aes67-macos-driver/NetworkEngine/PTP/StreamClocks.h`: a sender of a PTP domain announces the run's start time in its version while PTP is off, where before the grandmaster change it announced only its change count. It is a jump up, not a drop, and receivers take the higher version; a seed of zero would put the drop back after a restart. A domain that changes between no domain and a PTP one on remove and re-add may still drop a version; not reproduced.
- `packages/aes67-macos-driver/NetworkEngine/PTP/StreamClocks.h`: `followed()` reads `clocks_.diagnostics()` before `followedMutex_`, so a `setEnabled(false)` then `setEnabled(true)` in between lets the recheck pass and records a grandmaster from before the disable. Read the diagnostics under the lock, or bump a generation counter in `setEnabled`.
- `packages/aes67-macos-driver/NetworkEngine/StreamManager.cpp`: `announcedSessionVersion` is a one-line sum used once; the comment could sit at its call site instead.
- The PTP on-state is split across `ptpEnabled` and `ptpEnabledSaved`, and
  `withPTPEnabledDefault` changes the first after the load. One
  `std::optional<bool>` for the saved value and one role-aware accessor would
  hold it in one place.
- The driver's lookup of the settings file (`ConfigPaths.cpp`, stat and `S_ISREG`) can pick another file than the Manager reads (`DriverManager+PTP.swift`, `/Library/Application Support/...`).
- The Manager keeps the saved `ptpMasterCapable` and the derived
  `effectiveMasterCapable` for one concept (`DriverManager.swift`), and the rule
  that picks between them lives in a doc comment. Publish only the effective
  value, keep the saved one private as `savedMasterCapable`, and bind the toggle
  to the saved one.
- `CLAUDE.md` carries a GLOSSARY.md wording change in commit `61bb14a5`, unrelated
  to the PTP default. It was not split out: splitting needs a history rewrite on a
  branch that is already pushed.

### The rules for who measures can only be tested with sockets and waits

**Where:** `PTPDInterface::serviceLoop`
(`packages/aes67-macos-driver/NetworkEngine/PTP/PTPDInterface.cpp`).

**What happens:** which of the daemon and the slave is the source is decided
inside the loop that reads the socket. `TestPTPDInterface.cpp` covers the rules in
about 70 s of real time, so the sanitizer runs take it and the plain gate, which
leaves out `timing`, does not.

**Suggested fix:** a small class with no clock and no sockets, given the time and
what the daemon says, that holds the source and the next attempt and answers what
to do. Its cases then run in the plain gate.

### The clocks of domains that no stream uses any more pile up

**Where:** `StreamClocks::need`
(`packages/aes67-macos-driver/NetworkEngine/PTP/StreamClocks.h`).

**What happens:** a clock runs from the first stream of its domain until PTP is
disabled or the driver ends. Each change of a stream to a domain that has none
yet leaves the one before running, with two descriptors and four threads.

**Suggested fix:** after a while without a stream, stop a clock that is not
master capable. One that is may have other devices following it.

### The election is written per port

**Where:** `Grandmaster::elect`
(`packages/aes67-linux-ptpd/src`), `PTPMaster::evaluateBMCA` and
`PTPMaster::handleForeignAnnounce`, and `PTPSlave::handleAnnounce`
(`packages/aes67-macos-driver/NetworkEngine/PTP`).

**What happens:** the table of foreign masters and the comparison are shared,
and what is done with them is not. Both masters listen, wait a little for a
better one's second Announce and take over by the same rules, with the same
constants, written twice. They agree today, and a change to one leaves the other
behind. They are not quite alike: the Linux port also gives way to any master
while its Syncs are not sent or not stamped.

**Suggested fix:** one pure function beside the table, given the role, how long
the port has listened, its dataset and whether it can be followed, that answers
what it should be.

### The Linux grandmaster port does five things in one class

**Where:** `Grandmaster` (`packages/aes67-linux-ptpd/src/Grandmaster.cpp`).

**What happens:** the election, the return of the link, the two-step sending
with its time limit, the requests and the log line share one set of members. The
role changes in five places, and each clears its own part of `better_`,
`pendingSync_`, `masters_` and `lostSyncs_`. Nothing
behaves wrongly, but a new member has to be remembered in all of them. Whether
there is a reference is asked in every method that touches it.

**Suggested fix:** the election as in the entry above, the Sync that waits for
its timestamp in a class of its own, one function through which the role
changes, and a reference that does nothing in place of a null pointer.

### Smaller ones in PTP

- The status file of `packages/aes67-linux-ptpd` finds out whether the state has
  changed by writing it as JSON on every turn of the loop, two thousand times a
  second, and comparing the text (`StatusFile::update`). What counts as state is
  where one string ends. A struct for the state with a defaulted `operator==`,
  and one for what is measured, would be compared without text.
- The rule from a forced PTP role to the master capability is written twice:
  `withPTPRoleConstraint` (`PTPClock.cpp`) and `effectiveMasterCapable`
  (`DriverManager.swift`). The two cannot share code, since the Manager does not
  link the core; one shared table in `aes67-profiles` read by both sides, as the
  fixtures already are, would hold it.
- The slave says once why it cannot start, and `PTPDInterface` once that it could
  not: another reason later, or a second outage after a daemon that worked, leaves
  no line in the log. Keep the reason as text and log it when it changes or a
  daemon has measured since. `PTPMaster::start` has a copy of how the slave says
  it once (`startFailed_`, and a stream that writes nowhere): let
  `PTPSlaveSockets::open` and `PTPMaster::createSockets` give the reason back, and one shared helper log it.
- `PhaseLockedLoop`, and in `PTPClock` what is built on it, has no caller in
  production, and does not lock to a clock seconds away: remove it.
- The driver's `Tests/CMakeLists.txt` declares every target by hand, in about a
  thousand lines. A function, as `Tests/portable/CMakeLists.txt` has, would do.
- `PTPForeignMasterTable::record` tests the same condition twice in a row, and
  `qualified && isLive(now)` is written four times.
- `TestPTPT41Interop.cpp` and `TestPTPDelayExchange.cpp` keep copies of helpers
  that are in `Tests/support/PtpMessages.h`, whose header says that every builder
  is compared with the library's output; `delayReq`, `delayResp` and
  `version1Sync` are not.
- `Tests/support/PtpMessages.h:75` always sets the ptpTimescale flag of an
  Announce. t41-ptp clears it for the classes 13, 14, 58 and 193, so the cases
  of a locked box in `TestPTPMasterBoxInterop.cpp` replay an Announce that the
  library no longer sends. `aes67-linux-ptpd/src/PtpWire.cpp:80` sets it always
  too, and `Grandmaster.cpp` announces class 13 when locked.
- `DaemonSap.h`, `DaemonRtsp.h`, `DaemonRtsp.cpp` and `TestDaemonSAPInterop.cpp`
  say that the daemon is not carried here; it is `external/aes67-linux-daemon`.
- Half of `TestPTPDelayExchange.cpp` is about whom the master defers to and wants
  a suite of its own.
- `PTPPeerObserver.cpp:144`, `Discovery/RTCPMonitor.cpp:153` and
  `Discovery/MDNSBrowser.cpp:249` end their thread too when a wait fails, with
  `running_` left true. All the loops want the `poll()` form of `SelectWait.h`
  and one shared pause after a failure; then `addReadable()` and the `fd_set`
  form can go. Its comments still say "stop, do not spin" of a failure.
- What a slave measured is copied field by field four times: into a
  `PTPMeasurement` (`PTPSlave::reportMeasurement`), from there into the state and
  the diagnostics (`PTPDInterface::takeMeasurement`), into the daemon's status
  (`aes67ptpd.cpp`) and back into a `PTPMeasurement`
  (`PTPDInterface::serviceLoop`); `TestPTPDInterface.cpp` does the daemon's once
  more. A field that is added is easily left out of one. A pair of functions
  between `PTPMeasurement` and `PTPServiceStatus`, tested there and back, would
  do for the last three. `PTPSlave::updateDiagnostics` writes the same fields of
  the diagnostics again at each read.
- `TestSelectWait.cpp` has no case for an interrupted wait nor for an error of
  `poll()` itself.
- `packages/aes67-linux-audio/src/SessionBook.cpp` follows a restarted sender by
  time alone: two live sessions of one host with session id 0, the same name,
  different versions and an announce period over 90 s could alternate.

## Stopped senders

A sender stopped over IS-05 stays listed and keeps its channels until it is
started again or the driver restarts. That is the owner's decision, not a
defect. A refused restart does not release them either: the cause may pass, as
a channel limit or a socket failure does.

- `packages/aes67-macos-driver/Driver/AES67Device.cpp`: nothing removes a stopped sender for good before a driver restart. The Manager's removal only edits its own `config.json`, which the driver does not read.
- `packages/aes67-macos-driver/NetworkEngine/StreamManager.cpp`: stopping a sender over IS-05 saves `streams.json` without it, so it is gone after a driver restart instead of coming back.
- `packages/aes67-macos-driver/Driver/AES67Device.cpp`: `nmosSenderResources()` lists only transmitting senders, so IS-04 omits a stopped sender that IS-05 lists.
- `packages/aes67-macos-driver/Driver/AES67Device.cpp`: the stopped-sender registry is spread over `connectionSenders()`, `applySenderConnectionPatch()` and the header; a `StoppedSenders` class would hold it. The file is over 1000 lines.
- `packages/aes67-macos-driver/NetworkEngine/Discovery/ConnectionAPIServer.cpp`: each `senderActiveState()` and `receiverActiveState()` call syncs every resource, so listing N of them builds every SDP N times. One sync per listing would do.
- `packages/aes67-macos-driver/NetworkEngine/StreamManager.h`: the comment of `removeStream()` does not say that a driver restart releases the reserved channels too.
- `packages/aes67-macos-driver/Tests/TestAES67DeviceOffline.cpp`: "A Stopped Sender Whose Restart Is Refused Can Still Be Started Later" checks that the restart and the intruder are refused, not why.
- `packages/aes67-macos-manager/Models/DriverManager+PTP.swift`: the default `ptpEnabled` is written in four places (`PTPMasterSettings.h`, `DriverManager.swift`, and two branches of `loadPTPMasterSettings()`); one source of defaults would hold it.
- `packages/aes67-macos-manager/Views/PTPDiagnosticView.swift`: 1025 lines, already over 1000 before the PTP-on-by-default branch; the PTP section could move to its own file.
- `packages/aes67-macos-driver/NetworkEngine/PTP/CoreAudioClockSource.h`: a rewrapped comment line runs past the usual width.
- `packages/aes67-macos-manager/Models/DriverManager+PTP.swift`: `FileManager.fileExists` is false when the stat fails, so an existing but unreadable settings file counts as missing and shows PTP on; the driver reads it as off. A failed stat should count as existing.
