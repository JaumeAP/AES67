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
