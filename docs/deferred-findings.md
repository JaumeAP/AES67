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
  about once a minute, for as long as the stream lasts. The packets have to be
  paced from PTP. `PacketPacer` looks made for it, but it corrects the rate and
  never the phase, so what has already been lost would stay lost.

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

- **A device whose reads alternate between small and large loses audio.**
  `RingGuard` makes room for the smaller of two reads in a row, so that one
  stall is not taken for a large read. Reads of 1024 and 3072 in strict turn
  therefore get the room of the smaller, and about 8 % of the audio is missing.
  Two clients that read at different sizes can look like that. It has to look at
  more than two reads, and still forget a stall.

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

- **Two sinks of one name are one receiver to a controller.** The NMOS id of a
  receive stream is made from its name (`AES67Device::connectionReceivers` and
  `applyConnectionPatch`), so two called "Mix" are listed with
  the same id and a patch reaches the first. The other can be moved only from
  the device itself. The id has to come from the stream's own, which is saved
  with it; ids that controllers already hold for existing streams change once.

- **A saved stream that was not loaded is tried again only at the next start.**
  `StreamManager` keeps it in the file and lists it in `getUnloadedStreams`, and
  does nothing more with it when what was in its way changes: the device's
  sample rate, the profile, the channels another stream had. The device starts
  at 48 kHz, so one of 96 kHz is refused at every start. Try them again when one
  of those changes.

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

- **A sender with a receiver of the same name cannot be patched.**
  `AES67Device::applySenderConnectionPatch` finds the sender of a patch among the
  transmit sessions, and then its id by name among all streams, so it can get
  the receiver's: a move is refused, and `master_enable` false removes the
  receiver. `StreamManager` has to give the transmit sessions with their ids, as
  `getReceiveStreams` does.

- **`AES67_CONFIG_PATH` is not used while its file does not exist.** When it
  names a file still to be made and another settings file exists in one of the
  usual places, the constructor of `StreamConfigManager` and its
  `findExistingConfig` read that one and save over it. The
  variable has to be asked first and settle the matter when it is set. Until
  then a test that saves has to make its file first, as
  `Tests/support/ConfigFile.h` does.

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

- **A settings file edited by hand can still lose streams.** With a stray quote
  and a bracket in one string, `StreamConfigManager::entriesFromJSON` takes the
  bracket for the end of the list: the description `5" Mix 1]` hides its own
  entry and the ones after it. The file is copied to `.bak`, but the next save
  leaves them out of `streams.json`. Two stray quotes on one line are not
  noticed at all. The writer puts one field on each line, so every bracket
  between the first and the last quote of a value can be escaped.

- **A source filter that cannot be read opens the stream to any source.** An
  entry of `sourceFilters` with a stray quote is dropped with nothing logged, and
  with `sourceChosen` true the empty list then stands over the filters the sender
  announces. It has to be logged, and the stream loaded with `sourceChosen`
  false.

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

- **`ConnectionAPIServer` knows a changed resource by a string.**
  `syncResources` joins the fields of each sender and receiver into one and
  compares it with what `seeded_` kept, so a new field has to be added there by
  hand. Keep the structs and give them a defaulted `operator==`.

- **A media's own lines replace the session's by two helpers with a flag each.**
  `replaceSessionClock` and `replaceSessionFilters` (`SDPParser.cpp`) do the same
  for `a=ts-refclk` and `a=source-filter`, and `readLines` keeps for each whether
  the first has been seen. `splitSections` already has the lines of the session
  and of the media apart: leave out the session's there when the media has one
  of its own, and neither helper nor flag is needed.

- **`canCarry` answers two questions through a pointer that may be null.**
  `StreamManager::canCarry` skips the channel counts and compares other clocks when `inPlaceOf` is given. Split it into three:
  whether the device can carry the format, whether there are channels left for
  one more, and whether its clock agrees with a given one. A new stream asks
  the three, and one that moves asks the first and the last.

- **What decides whether a stream is admitted is in `StreamManager`.**
  `canCarry`, `validateSampleRate`, `validateChannelAvailability`,
  `validatePacketBudget` and `validateNetworkConfig` read a few settings and
  start nothing. A class of their own, given those settings, can be tested
  without a manager.

- **Adding a stream and loading one repeat the same steps.**
  `StreamManager::addNew`, and `loadSavedStream` with its caller, each ask
  whether the stream is admitted, insert it, keep its `StreamInfo`, let the lock
  go, settle the clocks and say that it is there. One function for a list of
  streams serves both.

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

- **`moveReceiver` decides what is logged for two callers.** It keeps quiet
  about a refusal it has already logged, which is right for announcements that
  repeat themselves; a controller that asks for the same move twice is refused
  the second time with nothing in the log. Return the reason, and let each
  caller log it.

- **The check on the unicast source in `evaluateSinkFollow` cannot fire in the
  driver.** It needs an announcement with a `sourceAddress` and no source
  filter, and the parser fills that address from a filter
  only. Remove it, with its case in `TestSinkFollow.cpp`.

- **The logs give the size of one ring for both.** `AES67Device` logs what
  `CalculateRingBufferSize` returns, 2048 frames, as the size of the ring and as
  its latency, in its constructor and in `SetSampleRate`; the input ring holds
  8192 and neither number is its latency. `ResizeRingBuffers` has no caller and
  resizes nothing.

- **The simulation in `TestPlayoutTiming.cpp` takes seven positional
  arguments.** `play(48, ppm, 1200.0, 1.0, true, block, 8192)` does not say what
  it asks for. A struct with a name and a default for each does.

- **`StreamChannelMapper::toJSON` does not escape the stream's name**, and
  `fromJSON` ends an entry at the first `}`, inside a name or not. The driver
  keeps its mappings in `streams.json` and not through these; use `jsonEscape`
  or remove the four functions.

- **`ConnectionAPIServer::parsePatch` has no caller in the driver.** Only
  `TestConnectionAPI.cpp` and `Tests/fuzz/FuzzDriverParsers.cpp` call it;
  requests are read by `ConnectionApi`. Remove
  it with its field readers and its tests, and give the fuzz harness
  `ConnectionApi::handle` to feed.

- **The receiver expands its channel list twice.** `RTPReceiver::prepareRings`
  lists the device channels it writes and `mapChannelsToDevice` works them out
  again from the mapping for each packet, with bounds checks of its own. And
  `carriedDeviceChannels` and `deviceChannelsRead` in `StreamChannelMapper.cpp`
  walk the same block or routes with the same checks, and differ in the shape of
  what they return. Let one function return the `ChannelRoute` pairs of a mapping
  and a width that exist, in stream order: the receiver goes through them, and
  the transmitter takes the first of each stream channel.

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

- **`CardRunner` says why a card stopped with two flags.** `lost_` and `stuck_`
  can be set in three ways that mean something and one that does not. One
  atomic enumeration (running, failed, stuck) says it.

## A sender that restarts may be followed only when its old session expires

**Where:** `isOutdated` in `packages/aes67-linux-audio/src/SessionBook.cpp`, and
`SAPSessionList::isBackAgain` for a session id of 0.

**What happens:** a device that begins its session versions again after a
restart, without a deletion for the last one, is taken for an older description
as long as the last one is listed. That is an hour or more now that sessions
expire as RFC 2974 sec 4 has it.

**Suggested fix:** a description that is announced again and again while the
newer one is silent for some announcements is the one that counts, as
`SessionDirectory::kHostTimeout` does for the hosts.

## Two parts of the standards that are not implemented

- **mDNS conflict defence (RFC 6762 sec 9).** `MdnsResponder`
  (`packages/aes67-ravenna/Ravenna/`) neither probes for its names nor answers
  a conflict, by choice (see `MdnsResponder.h`). Two devices with one name
  both answer for it, and a browser may show either.
- **Redundant legs (SMPTE ST 2022-7).** A stream is sent on one network, and of
  a description with two legs (`a=group:DUP`) the first one is received. When
  that network fails the audio stops, though the other leg goes on.

## An HTTP import writes the path of its URL as it came

**Where:** `packages/aes67-ravenna/Ravenna/HTTPClient.cpp`, the request line.

**What happens:** a CR or LF in the path of an `http://` URL splits the
request. The RTSP client escapes its path; this one does not.

**Suggested fix:** escape blanks, control characters and bytes above 0x7E as
`RTSPClient` does.

## Smaller ones

- An `rtsp://` import does not say which line of a description was refused:
  `SDPFetcher::fetchRTSP` refuses it first with a general sentence.
- `SDPWriter.cpp` writes `a=source-filter: incl IN IP4` for an IPv6 session too.
- The linear-time case of `TestSDPStandards.cpp` measures wall-clock time in a
  suite labelled `unit` only; it belongs in one labelled `timing`.
- A session known only by NMOS is listed with PTP domain 0 whatever its
  transport file states (`SessionList.merge`, in both places where it makes an
  entry from an NMOS candidate alone). `SDPClock.domain(in:)` reads it.
- `SDPParser` reads the domain of `a=ts-refclk:ptp=IEEE1588-2008:` only. It takes
  `a=clock-domain:PTPv2 <n>` without a reference clock, which our own `SDPWriter`
  writes, and `IEEE1588-2019:<gmid>:<n>` as domain 0.
- The first steps of the Manager (`QuickStartView.swift`) search for streams and
  never find any: `discoveredStreams` is only ever emptied, so the list, its row
  and `addDiscoveredStream` cannot be reached. Show the sessions that the driver
  has heard, as `DiscoveredSessionsView` does, or take that tab out.
- The TTL of a stream added in the Manager is lost at the next start:
  `StreamConfig`, what `config.json` holds of each, has no field for it. It goes
  with that file when the list comes from the driver.
- `SDPLines.swift` and `SDPImport.swift` take addresses and numbers that the
  driver refuses: `239.1.1.999`, `239.01.1.1`, port `+5004`, and whatever follows
  the `/` of a port or of a TTL. Numbers have to be digits only, and an address
  what `isInternetAddress` of `SDPFields.cpp` takes.
- `SDPLines.swift` checks only `c=`, `m=` and `a=rtpmap`, so it also takes a
  description that the driver refuses for having no `s=`, `v=1`, a bad `o=`,
  `t=`, `a=ptime`, `a=framecount` or `a=source-filter`, or an address that is not
  of the family stated. With several audios the two can choose different ones.
- `SDPLinesTests.swift` repeats by hand the cases of `TestSDPStandards.cpp` on
  which audio is chosen. One file of cases that both suites read would keep the
  two readers together.
- `SDPImport.swift` adds a session without a description as L24, 48 kHz and 2
  channels. The one way there is a description that is not UTF-8:
  `SetCFString` in `AES67Device.cpp` leaves it out. Refuse an empty one, and
  give the text to the Manager whatever its encoding.
- `StreamInfo.swift`: `refusal` looks at the sample rate before the 128 channels,
  so the device can be asked to change its rate for a stream that does not fit.
- `StreamInfo.swift`: nothing reaches `AddStreamResult.noChannels` any more.
- `DiscoveredSessionsView.swift` and `StreamListView.swift` each have the question
  about the sample rate and the second try. One view modifier that holds the
  pending `ParsedSDPInfo` would serve both.
- `SDPClock.swift` keeps a flag and a reset that the split of `SDPLines` into
  session and audio makes unnecessary.
- `SDPParser.cpp`: `readSections` gives its error through a parameter that
  `parseReadable` throws away, and `SAPListener.cpp` reads a refused description
  twice. One result with the session and the refusal would do.
- `aes67-macos-manager/build.sh` compiles again for a newer `*.swift` only, not
  when `build.sh` itself, with its flags and list of sources, is newer.
- `build-dmg.sh`, run on its own, packs an installer older than the Manager or the
  Controller. The `dmg` target builds them first.
- `aes67-macos-controller/README.md` does not list `SDPLines.swift` and
  `NoticeView.swift` among the files it compiles from the Manager, and
  `aes67-macos-manager/README.md` does not say that the disk image needs the
  driver built first.
- `SDPImport.swift` puts the whole address in the text of
  `invalidMulticastAddress`, however long. The other errors cut it at 120
  characters.
- `SDPImport.swift` and `SDPLines.isUsable` each have the list of what makes an
  audio usable. One property of `SDPLines` that says the problem would serve both.
- `SDPImport.swift`: `invalidSampleRate` carries a rate that can only be 0.
- The `generate*` helpers are declared in `SDPParser.h` though only
  `SDPWriter.cpp` uses them, `RTSPClient.h` includes the HTTP client for
  `toLower()`, and nothing in production reads the path that
  `RTSPClient::parseURL` returns.
- A sender of `aes67-audiod` may have as many channels as its packets hold, up
  to 64, and nothing says that more than 8 are not for everybody: an AES67
  receiver only has to take streams of 1 to 8 (AES67-2018 sec 7). A warning
  when the configuration is read does.
- `NetworkUtils::hasMulticastRoute` looks for a line of `netstat -rn` that starts
  with `239`. macOS sends multicast by its own `224.0.0/4`, so a Mac that needs
  nothing is told to add a route, or is not, by whether some group happens to be
  in the table. The warning also comes in the text for why a stream is refused,
  with one that is not.
- The Manager installs the driver with `ditto` over the bundle that is there,
  which leaves the files that the new version no longer has.
- `SettingsView.swift` shows the Manager's own version as the driver's;
  `DriverVersion` reads the driver's.
- `DriverManager.swift` goes on growing, and no test sees the order in which it
  installs: the copy, the login item, the daemon, and what is said of each. A
  `DriverInstaller` that is given its steps can be tested without a password.
- `DriverManager.uninstallDriver()` unregisters the daemon before it asks for the
  password. When that is cancelled the driver stays and the daemon is gone.
  There, where the device is switched on or off, where the discovery routes are
  set, at the button that restarts Core Audio and in `UninstallPlan.swift`,
  `killall` finding no `coreaudiod` still counts as a failure;
  `PrivilegedScript.restartCoreAudio` is the form that does not.
- `TestStreams.cpp` of `aes67-linux-audio` writes the loop of packets and
  periods out in almost every case, and `TestDebugLog.cpp` and
  `TestRTPReceiver.cpp` each catch stderr by hand. A helper for each does.
- The deadline of an HTTP or RTSP exchange does not bound the lookup of a host
  name: `getaddrinfo()` takes no time limit, so a DNS server that does not
  answer holds the caller for as long as the resolver is set to try.
- `NetworkUtils::joinMulticastGroup` and `leaveMulticastGroup` are called by
  tests only.
- `HTTPClient::perform` works the whole answer out again for every piece it
  receives: the head, the framing and all the chunks from the first one. The
  deadline bounds it, but a server that sends 1 MiB of tiny chunks and then
  single bytes costs a full core until then. Read to the end of the head, take
  the framing once, and let `decodeChunked` go on from where it was, as
  `RTSPClient::readResponse` does without the chunks. A body whose chunk lines
  alone take it over the limit is refused as "larger than 1048576 bytes", which
  is then not true, and no test sends one over the limit without a length.
- Text from the network reaches the log as it came: the host of a registry found
  over mDNS, in `AES67Device.cpp`, and the name of a transfer coding, through the
  error of `HTTPClient`. Either can hold line feeds and terminal escapes. The
  rule of `printable()` in `SDPParser.cpp` does, from a header they share.
- The reason a registry refused the node is logged at start-up only. `postNode()`
  sets it on the heartbeat thread as well, after a 404 or in a failover, where
  nobody reads it, and leaves the last one when no registry is valid. Log it in
  `postNode()` when it changes.
- `RTSPClient` takes an answer that states no length for as much body as came
  with its head, so a description sent in two pieces is cut. RFC 2326 sec 12.14
  has a missing length mean none.
- An answer with two `Transfer-Encoding` lines is refused with the name of the
  first only, which may be `chunked`.
- `Ravenna::headerValue()` is called by tests only.
- `RTSPClient.h` does not list a transfer coding among the answers it refuses,
  and two comments of `SAPSessionList.h` speak of a session id of 0 where no
  `o=` line counts too.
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

### The peer observer lists stations of version 1

**Where:** `PTPPeerObserver::deliverMessage`.

**What happens:** the peer observer does not check the version, so a version 1
station is listed as a master in domain 95.

**Suggested fix:** one check for all the receivers, `ptpCheckMessage` with the
domain as a parameter, which answers `NotOurs` for another domain, profile or
version and for less than a whole header.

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

### A lock outlives the Syncs it came from

**Where:** `PTPOffsetTracker` (`packages/aes67-core/NetworkEngine/PTP/`), which
counts measurements and has no clock, and `PTPSlave`, which times out Announces
only.

**What happens:** when a master's Syncs stop, or its answers to Delay_Req, while
its Announces continue, no measurement comes, so none disagrees. The slave stays
locked and the offset stays at the last one. Two clocks 200 ppm apart are a
millisecond off it after 5 s, and nothing says so. A doubt lasts as well: it is
Syncs that settle it, so when they stop during one, a running sender counts on
without the clock for as long as the lock lasts.

**Suggested fix:** a time without a measurement after which the slave is not
locked, counted in the Sync interval the master announces, as the receipt
timeout of the Announces is.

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

### A slave starts on another interface when its own has no address

**Where:** `PTPSlave::createSockets`
(`packages/aes67-macos-driver/NetworkEngine/PTP/PTPSlave.cpp`).

**What happens:** when the interface it is given has no IPv4 address yet, as one
may at boot, the group is joined on the system's default one. The start succeeds,
so nothing tries again when the address comes, and the slave stays unlocked until
Core Audio restarts.

**Suggested fix:** fail the start when an interface is named and has no address.
The attempt every five seconds does the rest.

### The clocks of domains that no stream uses any more pile up

**Where:** `StreamClocks::need`
(`packages/aes67-macos-driver/NetworkEngine/PTP/StreamClocks.h`).

**What happens:** a clock runs from the first stream of its domain until PTP is
disabled or the driver ends. Each change of a stream to a domain that has none
yet leaves the one before running, with two descriptors and four threads.

**Suggested fix:** after a while without a stream, stop a clock that is not
master capable. One that is may have other devices following it.

### The election and the parsing of an Announce are written per port

**Where:** `Grandmaster::elect` and `parseAnnounce`
(`packages/aes67-linux-ptpd/src`), `PTPMaster::evaluateBMCA` and
`PTPMaster::handleForeignAnnounce`, and `PTPSlave::handleAnnounce`
(`packages/aes67-macos-driver/NetworkEngine/PTP`).

**What happens:** the table of foreign masters and the comparison are shared,
and what is done with them is not. Both masters listen, wait a little for a
better one's second Announce and take over by the same rules, with the same
constants, written twice. Three functions fill the same struct from the octets
of an Announce. They agree today, and a change to one leaves the other behind.
They are not quite alike: the Linux port also gives way to any master while its
Syncs are not sent or not stamped.

**Suggested fix:** a `ptpParseAnnounce` in `aes67-core`, beside
`ptpCheckMessage`, and one pure function beside the table, given the role, how
long the port has listened, its dataset and whether it can be followed, that
answers what it should be.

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

- In `packages/aes67-linux-ptpd/src/ReferenceLoop.cpp`, ten bad edges in a row
  reset the servo and command 0 ns/s also after a lock, so the learned frequency
  is lost and the clock runs at the crystal's own rate. It is announced as not
  locked meanwhile. Keep the last locked frequency and reset to that.
- `packages/aes67-linux-ptpd/src/ReferenceLoop.cpp` sets the servo's gains in
  three places, and `unlock` ignores the longest gap: one `retune()`.
- `packages/aes67-linux-ptpd/src/Grandmaster.cpp`: `followUpPendingSync` logs
  `syncsWithoutFollowUp + 1` before it is counted; keep the sequence id in a
  local and log after the call.
- `packages/aes67-linux-ptpd/src/Grandmaster.cpp`: the wait after lost Syncs
  also doubles while the box is alone, so a standby switched on later may leave
  it passive for up to an hour. Double only if it gave way since the last stop.
- `packages/aes67-linux-ptpd/src/Grandmaster.cpp`: the count of lost Syncs
  survives a passive spell; clear `lostSyncs_.inARow` in `giveWayTo`.
- `packages/aes67-linux-ptpd/src/Grandmaster.cpp`: a Sync that fails to send
  counts at once, so ten take about 1 s and not the 2 s the README gives. Ask
  also that the run lasts that long, or document it.
- `packages/aes67-linux-ptpd/src/Grandmaster.h`: the comment of `worksSince`
  says "when one last did", but it is set at the first stamp after failing.
- `packages/aes67-linux-ptpd/Tests/TestGrandmaster.cpp` is at 1000 lines: move
  `CapturedStderr` to `Tests/support/`, and let `now()` count from `upFor`.
- The status file of `packages/aes67-linux-ptpd` finds out whether the state has
  changed by writing it as JSON on every turn of the loop, two thousand times a
  second, and comparing the text (`StatusFile::update`). What counts as state is
  where one string ends. A struct for the state with a defaulted `operator==`,
  and one for what is measured, would be compared without text.
- In `packages/aes67-linux-ptpd/src/main.cpp`, how often the packets cut short
  are counted, that they are warned of once, and that the count goes into the
  status at two places, is in the only file that no unit test reaches. A
  `TruncationWatch::poll(now)` that says when to warn, and one function that
  makes the status, would do.
- In `PTPDInterface`, a slave that cannot start while a daemon with no lock is the
  source clears what the diagnostics say of that daemon until its next status,
  every five seconds. `startSlave()` should not clear while the daemon is the
  source.
- The slave says once why it cannot start, and `PTPDInterface` once that it could
  not: another reason later, or a second outage after a daemon that worked, leaves
  no line in the log. Keep the reason as text and log it when it changes or a
  daemon has measured since. `PTPMaster::start` has a copy of how the slave says
  it once (`startFailed_`, and a stream that writes nowhere): let `createSockets`
  of both give the reason back, and one shared helper log it.
- The comment on `PTPDInterface` in its header says that a change of source needs
  a daemon that locks or loses its lock; one that goes silent changes it too, and
  a slave waits two seconds at the start if there is a socket.
- "Stub mode" is still said of a slave that cannot bind, or of a clock with no
  lock, in the head of `PTPDInterface.cpp` and in `PTPClock.cpp`.
- `TestPTPArbitrator.cpp` and `TestPTPArbitratorRole.cpp` bind the same two ports,
  and a `REQUIRE` that fails in `TestPTPDInterface.cpp` while stderr is caught
  leaves it pointing at a buffer that is gone.
- The comment on timeouts in the driver's `Tests/CMakeLists.txt` names a slowest
  suite of 2.2 s; `PTPDInterface` takes about 70.
- `PhaseLockedLoop`, and in `PTPClock` what is built on it, has no caller in
  production, and does not lock to a clock seconds away: remove it.
- `PTPSlave::receiveThread` still waits with `select()` and ends its thread when
  that fails, with the slave running and deaf. The `poll()` form of
  `waitReadable` in `SelectWait.h`, as `PTPMaster::receiveThread` uses it, has
  room for any descriptor, and the loop can try again.
- An Announce is parsed in `PTPSlave::handleAnnounce` and in
  `PTPMaster::handleForeignAnnounce`, with the offsets written in both files.
- The interval the parent announces is kept twice, in the record of the foreign
  master table and in `advertisedAnnounceIntervalMs_`, and bounded by two
  functions, `announceIntervalOf` and `PTPSlave::logIntervalToMs`.
- The driver's `Tests/CMakeLists.txt` declares every target by hand, in about a
  thousand lines. A function, as `Tests/portable/CMakeLists.txt` has, would do.
- `PTPMaster::evaluateBMCA` asks for the competitor and for a better one still to
  qualify under two locks and with two times. An Announce between them can make
  the port master for one tick of 200 ms. One lock and one time are enough.
- `PTPSlave::stop` keeps the table of foreign masters until the next `start`.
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
- `PtpMessages.h:8` names `ptp-base.cpp`; the builders are in `ptp-send.cpp`.
  `TestPTPMasterBoxInterop.cpp` names `src/profiles.cpp` and `src/main.cpp`
  without saying that they are the box's own files.
- `DaemonSap.h`, `DaemonRtsp.h`, `DaemonRtsp.cpp` and `TestDaemonSAPInterop.cpp`
  say that the daemon is not carried here; it is `external/aes67-linux-daemon`.
- The driver's `CMakeLists.txt:229` and `scripts/gate.sh:110` still speak of the
  core as `external/aes67-core` and as a repository of its own.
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
- `PTPSlave` has an `offset_` and an `offsets_`: what it publishes and what it
  works out from. Names that say which is which would do.
- `TestSelectWait.cpp` has no case for an interrupted wait nor for an error of
  `poll()` itself.
- `Tests/CMakeLists.txt`: "handed to it the same way", above `TestPTPSlave`,
  means `TestPTPMasterBoxInterop`, and another target now stands between them.

## Push gate

- `.githooks/pre-push`: the dependency-map test is skipped when the selection is
  `none`, so a push that adds a dependency only to a Linux package goes unnoticed.
- `scripts/test-gate-select.sh`: `grep.lineNumber` or `color.ui=always` in the
  user's git configuration breaks the dependency list and blocks the push.
- `scripts/gate-select.sh`: the base is assumed to have passed and a release tag
  answers `none`; `refs/tags/*` should answer `all`.
- `packages/aes67-macos-driver/scripts/gate.sh`: the header still says the GitHub
  workflow was deleted.
- `.githooks/pre-push`: the analysis prompt lost its trailing space.
