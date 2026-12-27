# Deferred findings

Faults that are known, understood and not fixed yet. Each entry says what
happens, why, and what the fix would be. Remove an entry with the change that
fixes it.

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

## A receive stream of a nameless session does not follow its source

**Where:** `StreamManager::updateReceiveStreamsFromAnnouncement` and
`evaluateSinkFollow` (`packages/aes67-macos-driver/NetworkEngine/`).

**What happens:** a session with `s=-` or `s= ` is stored under a name made
from its address and port, and an announcement with no name is not matched with
any stream. When the sender moves, the stream stays on the old group and
nothing says so.

**Suggested fix:** match a nameless announcement by the user, session id and
address of its `o=` line, which are saved with the stream.

## Comparing nameless SAP announcements reads both descriptions again

**Where:** `SAPListener::sameSession`
(`packages/aes67-macos-driver/NetworkEngine/Discovery/SAPListener.cpp`).

**What happens:** with no message id hash and no name, the `o=` lines are read
from both texts for every listed entry, under the lock: 0.8 ms a packet with 50
entries. About 1250 such packets a second keep the listener busy and real
announcements are lost. Audio does not take this lock.

**Suggested fix:** work out the origin identity once in `parseAnnouncement()`
and keep it in `SAPAnnouncement`. Moving `originIdentity` to `SDPFields` at the
same time takes `SessionDirectory` out of the packet reader.

## A SAP deletion without a hash removes nothing

**Where:** `SAPListener::parseAnnouncement`, which returns before it reads the
payload of a deletion.

**What happens:** a deletion whose message id hash is 0 matches no session, and
the session stays listed until its timeout of 300 seconds.

**Suggested fix:** read the `o=` line that a deletion carries (RFC 2974 sec 6)
and compare it as an announcement's.

## A session heard only by SAP leaves the list while it is still announced

**Where:** `SAPListener`, which calls its callbacks for new sessions only, and
`SessionDirectory`, which drops an entry 300 seconds after it last heard of it.
The directory has no limit of size either, and drops old entries only when the
list is read.

**Suggested fix:** pass repeats on as a refresh, and bound the directory.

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
- `SAPListener` reads `s=`, `c=` and `m=` itself, through two functions
  `SDPParser` exposes only for that. One function that returns what could be
  read of a refused description would do.
- The `generate*` helpers are declared in `SDPParser.h` though only
  `SDPWriter.cpp` uses them, `RTSPClient.h` includes the HTTP client for
  `toLower()`, and nothing in production reads the path that
  `RTSPClient::parseURL` returns.

## PTP

### A grandmaster on the PTP timescale is 37 seconds away

**Where:** `PTPSlave` (`packages/aes67-macos-driver/NetworkEngine/PTP/`),
`handleAnnounce` and the times t2 and t3.

**What happens:** a grandmaster on the PTP timescale sends TAI, which is ahead
of UTC by the `currentUtcOffset` of its Announce (octets 44 and 45), 37 seconds
today. The slave takes t2 from `SO_TIMESTAMP` and t3 from `CLOCK_REALTIME`,
which are UTC, and reads neither that offset nor the flags that go with it in
the second octet of flagField: `currentUtcOffsetValid` (0x04) and `ptpTimescale`
(0x08). The offset it measures is therefore about 37 seconds, and lock needs one
below 10 ms (`kLockToleranceNs`), so it never locks. This driver's own master
sends its system time with both flags clear and is not affected.

**Suggested fix:** keep the offset and both flags of the parent's Announce and,
when both flags are set, add that many seconds to t2 and t3. A change of the
offset, at a leap second, resets the filters as a new parent does.

**To decide first:**

1. What to do when `ptpTimescale` is set and `currentUtcOffsetValid` is not,
   which is what a grandmaster with no traceable time says: use the offset it
   announces all the same, or refuse to lock and say why.
2. Which timescale the driver works in. `PTPClock` applies the measured offset
   to local time, so its consumers need the same conversion, or they would take
   a UTC time for the master's.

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

### ThreadSanitizer reports races on `std::cout` in PTPLoopback

**Where:** `Tests/TestPTPLoopback.cpp` and the log lines of `PTPSlave.cpp`, in
`packages/aes67-macos-driver`.

**What happens:** the test prints from its main thread while the slave's
receive thread logs the master it follows, with `std::hex` and `std::dec`. The
stream's formatting state is shared and has no lock, so ThreadSanitizer reports
three races. None is on the engine's data; at worst a number is printed in the
wrong base.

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
   `clearLock` writes 255. On the path of the privileged daemon, and only
   there, `isConnected` stays true with no master to name: it says that the
   daemon answers.

**Suggested fix:** export the count, and fill it, the class and the accuracy
from the master in that role. Call `clearLock` wherever the state starts anew.

### The master hears messages that the slave refuses

**Where:** `PTPMaster::receiveThread`, against the majorSdoId check of
`PTPSlave::dispatchMessage`; and `PTPPeerObserver::deliverMessage`.

**What happens:** the master does not read the top half of octet 0, so better
Announces of another profile in the same domain, over UDP, make it passive while
the slave ignores them: the Mac neither serves nor locks. The peer observer does
not check the version, so a version 1 station is listed as a master in domain 95.

**Suggested fix:** one check for all the receivers, `ptpCheckMessage` with the
domain as a parameter, which answers `NotOurs` for another domain, profile or
version and for less than a whole header.

### What the slave knows of its parent is 18 loose members

**Where:** `PTPSlave::forgetParent` and `PTPSlave::resetPathDelay`
(`packages/aes67-macos-driver/NetworkEngine/PTP/PTPSlave.cpp`).

**What happens:** the parent, the exchanges in flight, the advertised intervals,
both filters, the drift and the lock are separate members, and forgetting the
parent means clearing each by hand. One added later and not cleared there carries
over from a master to the next, which is a fault this class has had.

**Suggested fix:** hold them as values that are replaced whole, in a class of
`aes67-core` with no sockets or threads. The slave keeps the sockets, and the
arithmetic is tested without one.

### The slave accepts an Announce of its own port

**Where:** `PTPSlave::handleAnnounce`, against `PTPMaster::handleForeignAnnounce`,
which drops its own.

**What happens:** the driver's master and its slave build their identity from the
same interface. When the host hands the segment over from one to the other, an
Announce the master sent just before is still to be read, and the slave takes it
for a foreign master's.

**To decide first:** `aes67ptpd` and the driver's master have the same identity
when they run on one Mac. A slave that refuses its own identity would then refuse
the daemon, so they need different port numbers, or another way to be told apart.

**Suggested fix:** once that is settled, drop an Announce whose source port is
this one.

### Any jump of the offset counts as a drift

**Where:** the drift estimate in `PTPSlave::calculateOffset`.

**What happens:** the change of the filtered offset over at least half a second is
taken for a drift, whatever its size. Only one that does not fit in 64 bits is
left out. A master that steps its clock by a second is reported as a drift of up
to 1e8 ppb, which then fades over many Syncs, while no crystal is off by more than
a few hundred thousand ppb.

**Suggested fix:** a bound on what a drift can plausibly be. A change above it is
a step: leave the drift as it was and measure from the new offset on, as is done
now when the subtraction overflows.

### Smaller ones in PTP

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
- Half of `TestPTPDelayExchange.cpp` is about whom the master defers to and wants
  a suite of its own.
- `PTPPeerObserver.cpp:144`, `Discovery/RTCPMonitor.cpp:153` and
  `Discovery/MDNSBrowser.cpp:249` end their thread too when a wait fails, with
  `running_` left true. All the loops want the `poll()` form of `SelectWait.h`
  and one shared pause after a failure; then `addReadable()` and the `fd_set`
  form can go. Its comments still say "stop, do not spin" of a failure.
- `TestSelectWait.cpp` has no case for an interrupted wait nor for an error of
  `poll()` itself.
- `Tests/CMakeLists.txt`: "handed to it the same way", above `TestPTPSlave`,
  means `TestPTPMasterBoxInterop`, and another target now stands between them.
