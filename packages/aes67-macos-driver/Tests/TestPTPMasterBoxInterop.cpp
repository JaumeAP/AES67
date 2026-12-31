//
// TestPTPMasterBoxInterop.cpp
// AES67 macOS Driver
//
// PTPSlave against the traffic the AES67-MasterBox actually puts on the
// wire.
//
// The other PTP suites check this slave against itself: TestPTPLoopback
// pairs it with our own PTPMaster, which agrees with it by construction.
// That says nothing about the grandmaster this driver is meant to follow,
// a Teensy 4.1 running JaumeAP/t41-ptp, and until this file existed the two had only ever been compared
// by reading their source side by side.
//
// So the messages here are not invented: every byte is written where
// `packages/t41-ptp/src/ptp/ptp-send.cpp` writes it -- `initPTPMessage` for the
// common header, `announceMessage`, `syncMessage`, `followUpMessage` and
// `delayResponseMessage` for the rest -- with the values the box's default
// profile announces (`src/profiles.cpp` of the box's own firmware, not of this
// repository: domain 0, 8 sync per second, announce every second, priority1 and
// priority2 128) and the clockClass it swings between (the box's `src/main.cpp`:
// 248 free-running, 13 once the word clock has it locked).
//
// It is a replay, not a capture. A capture off the real box would be worth
// more and would go in the same shape: bytes in through deliverMessage(),
// state out through the getters.
//
// What keeps the replay honest is the last case in this file: the same
// builders, given the library's own default parameters, have to produce the
// bytes the library produces when it runs -- read from
// packages/t41-ptp/test/fixtures/t41-master.txt, which its host build
// generates. The cases before that one exercise the box's DEPLOYED profile
// (logSyncInterval -3, logAnnounceInterval 0, clockClass 13 once locked),
// which the bare library defaults in that fixture do not carry, so they stay
// hand-built on purpose. TestPTPT41Interop.cpp replays the fixture itself.
//
// What the slave owes to any master, not to this one, is in TestPTPSlave.cpp.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "support/PtpFixture.h"
#include "support/PtpMessages.h"

#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPSlave.h"

#include <array>
#include <cstdint>
#include <vector>

using namespace AES67;
using namespace AES67::Testing;

namespace {

// The box's clock identity, an EUI-64 built from the Teensy's MAC the way
// the library does it.
constexpr std::array<uint8_t, 8> kBoxClockId{0x04, 0xE9, 0xE5, 0xFF,
                                             0xFE, 0x12, 0x34, 0x56};
// A second grandmaster, for the comparisons that need two.
constexpr std::array<uint8_t, 8> kOtherClockId{0x00, 0x1D, 0xC1, 0xFF,
                                               0xFE, 0xAA, 0xBB, 0xCC};

constexpr uint8_t kClockClassLocked = 13;    // src/main.cpp
constexpr uint8_t kClockClassFree = 248;

PTPSlaveConfig boxFacingConfig() {
    PTPSlaveConfig config;
    config.domain = 0;              // the box's every profile is domain 0
    config.interfaceName = "lo0";   // never opened: nothing here calls start()
    return config;
}

/// Missing is not fatal here: this suite checks a subset and says so when
/// there is nothing to check against.
std::vector<EmittedMessage> generatedFixture() {
    return readEmittedFixture(T41_FIXTURE_PATH);
}

std::array<uint8_t, 8> clockIdentityOf(const std::vector<uint8_t>& message) {
    std::array<uint8_t, 8> identity{};
    for (size_t i = 0; i < identity.size(); ++i) identity[i] = message[20 + i];
    return identity;
}

uint16_t sequenceOf(const std::vector<uint8_t>& message) {
    return static_cast<uint16_t>((message[30] << 8) | message[31]);
}

uint64_t timestampOf(const std::vector<uint8_t>& message) {
    uint64_t seconds = 0;
    for (int i = 0; i < 6; ++i) seconds = (seconds << 8) | message[34 + static_cast<size_t>(i)];
    uint32_t nanos = 0;
    for (int i = 0; i < 4; ++i) nanos = (nanos << 8) | message[40 + static_cast<size_t>(i)];
    return seconds * 1000000000ULL + nanos;
}

} // namespace

TEST_CASE("The box's Announce is taken, and its interval with it") {
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));

    const PTPDiagnostics diag = diagnosticsOf(slave);
    CHECK(diag.isConnected);
    CHECK(diag.announceMessagesReceived == 2);
    CHECK(diag.clockClass == kClockClassFree);
    CHECK(diag.clockAccuracy == kAccuracyUnknown);
    CHECK(slave.getClockClass() == kClockClassFree);

    // logAnnounceInterval 0 is one per second, which is what the default
    // profile sends and what the announce timeout is then measured against.
    CHECK(slave.getAdvertisedAnnounceIntervalMs() == 1000);
}

TEST_CASE("A free-running box is followed rather than ignored") {
    // clockClass 248 says "not traceable", which is what the box announces
    // until the word clock has it locked. Refusing it would leave this
    // driver with no reference at all during that window, and the box's
    // free-running oscillator still beats the local clock.
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    CHECK(diagnosticsOf(slave).isConnected);
}

TEST_CASE("Between two boxes, the locked one wins") {
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK(slave.getClockClass() == kClockClassLocked);

    // And the standby profile stays out of the way: priority1 200 loses to
    // 128 whatever its clockClass says.
    deliverMaster(slave, announce(kBoxClockId, kClockClassLocked, 200));
    CHECK(slave.getClockClass() == kClockClassLocked);
    CHECK(diagnosticsOf(slave).masterClockID != "");
}

TEST_CASE("Two masters alike but for the accuracy are told apart") {
    // The dataset comparison reaches clockAccuracy before priority2. Only
    // priority1, clockClass and priority2 were compared until 2026-09-03,
    // so this pair used to come out equal and the first one heard kept the
    // port whatever the second one was worth.
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassLocked, 128, 128, 0,
                                  kAccuracyUnknown));
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked, 128, 128, 0,
                                  0x21 /* within 100 ns */));
    CHECK(diagnosticsOf(slave).clockAccuracy == 0x21);
}

TEST_CASE("Sync and Follow_Up carry the offset") {
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassLocked));

    // One cycle with numbers chosen so the arithmetic is readable: the box
    // sends at t1, this slave's clock reads t2 when it arrives. No Delay_Req
    // has gone out, so the path delay is still zero and the offset comes out
    // as t2 - t1 -- the sum of the real offset and the link delay, which is
    // exactly what a slave knows before it has measured the link.
    const uint64_t t1 = 1000000000ULL;
    const uint64_t t2 = 1001100000ULL;

    deliverEvent(slave, sync(kBoxClockId, 7), t2);
    deliverGeneral(slave, followUp(kBoxClockId, 7, t1));

    const PTPDiagnostics diag = diagnosticsOf(slave);
    CHECK(diag.syncMessagesReceived == 1);
    CHECK(diag.followUpMessagesReceived == 1);
    CHECK(slave.getOffsetNs() == static_cast<int64_t>(t2 - t1));

    // 8 sync per second, which is what the default profile advertises.
    CHECK(slave.getAdvertisedSyncIntervalMs() == 125);
}

TEST_CASE("A Follow_Up for another Sync is not taken") {
    PTPSlave slave(boxFacingConfig());
    // The Announce first, as on the wire: with no master chosen there is
    // nobody whose Sync this slave may take (sec 9.5.4).
    deliverMaster(slave, announce(kBoxClockId, kClockClassLocked));
    deliverEvent(slave, sync(kBoxClockId, 7), 1001100000ULL);
    deliverGeneral(slave, followUp(kBoxClockId, 8, 1000000000ULL));

    // It is counted as received, because it was: the counters say what came
    // off the wire. What matters is that its t1 went nowhere, so no offset
    // was ever computed from a timestamp belonging to another cycle.
    const PTPDiagnostics diag = diagnosticsOf(slave);
    CHECK(diag.syncMessagesReceived == 1);
    CHECK(diag.followUpMessagesReceived == 1);
    CHECK(slave.getOffsetNs() == 0);
}

TEST_CASE("A one-step Sync is refused, and counted") {
    // The box is two-step. `twoStepOnly` says to follow only those, and it
    // was read by nobody until 2026-09-03: a one-step master was taken
    // regardless of the setting.
    PTPSlave slave(boxFacingConfig());
    deliverEvent(slave, sync(kBoxClockId, 7, -3, /*twoStep=*/false), 1001100000ULL);

    CHECK(slave.getOneStepRejectedCount() == 1);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 0);
}

TEST_CASE("The rate the box asks Delay_Req at comes off its Delay_Resp") {
    PTPSlave slave(boxFacingConfig());
    // The box has to be the chosen master first: the rate is its to ask.
    deliverMaster(slave, announce(kBoxClockId, kClockClassLocked));
    // Nothing is pending, so the measurement goes nowhere -- but the rate
    // the master is asking of everyone is worth having either way, and
    // logMinDelayReqInterval 0 is one per second.
    deliverGeneral(slave, delayResp(kBoxClockId, 3, 1000200000ULL, slave.getPortIdentity()));
    CHECK(slave.getAdvertisedDelayReqIntervalMs() == 1000);
    CHECK(diagnosticsOf(slave).delayRespMessagesReceived == 1);
}

TEST_CASE("The hand-written messages are the ones the library really emits") {
    // The builders above model PTPBase::initPTPMessage and friends. Given the
    // parameters the library uses when nothing configures it, they have to
    // come out byte for byte as the library's own output: anything else means
    // this file has drifted from the implementation it claims to mirror, and
    // every case above is then testing a message no box ever sends.
    const std::vector<EmittedMessage> emitted = generatedFixture();
    REQUIRE_FALSE(emitted.empty());

    const EmittedMessage announceEmitted = firstNamed(emitted, "Announce");
    const EmittedMessage syncEmitted = firstNamed(emitted, "Sync");
    const EmittedMessage followUpEmitted = firstNamed(emitted, "Follow_Up");
    REQUIRE(announceEmitted.bytes.size() == 64);
    REQUIRE(syncEmitted.bytes.size() == 44);
    REQUIRE(followUpEmitted.bytes.size() == 44);

    const std::array<uint8_t, 8> libraryClockId = clockIdentityOf(announceEmitted.bytes);

    CHECK(announce(libraryClockId, announceEmitted.bytes[48],
                   announceEmitted.bytes[47], announceEmitted.bytes[52],
                   static_cast<int8_t>(announceEmitted.bytes[33]),
                   announceEmitted.bytes[49],
                   static_cast<uint16_t>((announceEmitted.bytes[50] << 8) |
                                         announceEmitted.bytes[51]),
                   sequenceOf(announceEmitted.bytes)) == announceEmitted.bytes);

    CHECK(sync(libraryClockId, sequenceOf(syncEmitted.bytes),
               static_cast<int8_t>(syncEmitted.bytes[33])) == syncEmitted.bytes);

    CHECK(followUp(libraryClockId, sequenceOf(followUpEmitted.bytes),
                   timestampOf(followUpEmitted.bytes),
                   static_cast<int8_t>(followUpEmitted.bytes[33])) == followUpEmitted.bytes);
}
