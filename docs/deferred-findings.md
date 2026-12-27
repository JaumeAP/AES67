# Deferred findings

Faults that are known, understood and not fixed yet. Each entry says what
happens, why, and what the fix would be. Remove an entry with the change that
fixes it.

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
