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
- `SAPListener.h` says that a hash of 0 falls back to name and address. For a
  session with no name it falls back to the `o=` line.
- An import case in `TestStreamManager.cpp` does not switch auto-save off.
- `SAPListener` reads `s=`, `c=` and `m=` itself, through two functions
  `SDPParser` exposes only for that. One function that returns what could be
  read of a refused description would do.
- The `generate*` helpers are declared in `SDPParser.h` though only
  `SDPWriter.cpp` uses them, `RTSPClient.h` includes the HTTP client for
  `toLower()`, and nothing in production reads the path that
  `RTSPClient::parseURL` returns.
