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
// a Teensy 4.1 running JaumeAP/t41-ptp on the `integration/master-box`
// branch, and until this file existed the two had only ever been compared
// by reading their source side by side.
//
// So the messages here are not invented: every byte is written where
// `lib/t41-ptp/src/ptp/ptp-base.cpp` writes it -- `initPTPMessage` for the
// common header, `announceMessage`, `syncMessage`, `followUpMessage` and
// `delayResponseMessage` for the rest -- with the values the box's default
// profile announces (`src/profiles.cpp`: domain 0, 8 sync per second,
// announce every second, priority1 and priority2 128) and the clockClass it
// swings between (`src/main.cpp`: 248 free-running, 13 once the word clock
// has it locked).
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
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "support/PtpFixture.h"
#include "support/PtpMessages.h"

#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPSlave.h"

#include <array>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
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

PTPDiagnostics diagnosticsOf(const PTPSlave& slave) {
    PTPDiagnostics diag;
    slave.updateDiagnostics(diag);
    return diag;
}

/// Follows the box and asks for its first delay (sequence 1), with one Sync
/// that took `masterToSlaveNs` by the two clocks. Returns when it asked, t3.
uint64_t askedOver(PTPSlave& slave, uint64_t masterToSlaveNs) {
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    deliverSyncPair(slave, kBoxClockId, 1, 1000000000ULL, 1000000000ULL + masterToSlaveNs);
    constexpr uint64_t kT3 = 1500000000ULL;
    REQUIRE(slave.beginDelayReq([] { return kT3; }).has_value());
    return kT3;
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

TEST_CASE("gPTP traffic on the same domain is left alone") {
    // majorSdoId 1 is 802.1AS. Same wire, same domain number, another
    // profile: following it would be following a clock this driver has no
    // business on.
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassLocked, 128, 128, 0,
                                  kAccuracyUnknown, kVarianceUnknown, 1,
                                  /*majorSdoId=*/1));

    CHECK(slave.getSdoIdMismatchCount() == 2);
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
}

TEST_CASE("With no master chosen there is nothing to synchronise to") {
    // IEEE 1588-2008 sec 9.5.4: the messages used are the parent's, and the
    // parent is whoever the Announce messages elected. Before one, nobody.
    PTPSlave slave(boxFacingConfig());
    deliverSyncPair(slave, kBoxClockId, 7, 1000000000ULL, 1001100000ULL);
    deliverGeneral(slave, delayResp(kBoxClockId, 3, 1000200000ULL, slave.getPortIdentity()));

    CHECK(slave.getOffsetNs() == 0);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 0);
    CHECK(slave.getAdvertisedDelayReqIntervalMs() == 0);
}

TEST_CASE("Only the chosen master's Sync and Follow_Up move the offset") {
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassLocked));
    deliverSyncPair(slave, kBoxClockId, 7, 1000000000ULL, 1000005000ULL);
    REQUIRE(slave.getOffsetNs() == 5000);

    // Another clock of the domain, half a second out.
    deliverSyncPair(slave, kOtherClockId, 8, 1000000000ULL, 1500000000ULL);
    CHECK(slave.getOffsetNs() == 5000);

    // The same clock's second port is another master as well.
    deliverSyncPair(slave, kBoxClockId, 9, 1000000000ULL, 1500000000ULL, 2);
    CHECK(slave.getOffsetNs() == 5000);

    // The Follow_Up has to come from the Sync's sender: the sequence alone
    // says nothing, every master counts its own.
    deliverEvent(slave, sync(kBoxClockId, 10), 2000005000ULL);
    deliverGeneral(slave, followUp(kOtherClockId, 10, 1000000000ULL));
    CHECK(slave.getOffsetNs() == 5000);
    // And the right one still finds its Sync waiting.
    deliverGeneral(slave, followUp(kBoxClockId, 10, 2000000000ULL));
    CHECK(slave.getOffsetNs() == 5000);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 2);
}

TEST_CASE("One forged Announce changes nothing, two make a master") {
    // sec 9.3.2.5. The best clock imaginable, announcing every 32 s: taken at
    // its first word it would hold the port for 96 s with every Sync of the
    // real master refused.
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked));
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked));
    REQUIRE(diagnosticsOf(slave).isConnected);
    const std::string box = slave.getGrandmasterID();

    const Message forged = announce(kOtherClockId, 6, 0, 128, 5);
    deliverGeneral(slave, forged);
    CHECK(slave.getGrandmasterID() == box);
    deliverSyncPair(slave, kBoxClockId, 1, 1000000000ULL, 1000005000ULL);
    CHECK(slave.getOffsetNs() == 5000);

    deliverGeneral(slave, forged);
    CHECK(slave.getGrandmasterID() != box);
}

TEST_CASE("A master 255 steps away is not one") {
    constexpr ClockId kRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, relayedBy(announce(kBoxClockId, 6), kRelay, 255));
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
    deliverMaster(slave, relayedBy(announce(kBoxClockId, 6), kRelay, 254));
    CHECK(diagnosticsOf(slave).isConnected);
}

TEST_CASE("A new master's offset is not averaged with the last one's") {
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    deliverSyncPair(slave, kBoxClockId, 1, 1000000000ULL, 1000008000ULL);
    // The Sync of the old master is left without its Follow_Up.
    deliverEvent(slave, sync(kBoxClockId, 2), 2000008000ULL);

    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    deliverGeneral(slave, followUp(kBoxClockId, 2, 2000000000ULL));
    deliverSyncPair(slave, kOtherClockId, 5, 3000000000ULL, 3000002000ULL);
    CHECK(slave.getOffsetNs() == 2000);
}

TEST_CASE("The quality of a lost master is not reported any more") {
    PTPSlave slave(boxFacingConfig());
    const auto describesNobody = [&] {
        const PTPDiagnostics diag = diagnosticsOf(slave);
        return slave.getClockClass() == 255 && slave.getClockAccuracy() == 0xFE &&
               diag.clockClass == 255 && diag.clockAccuracy == 0xFE &&
               slave.getGrandmasterID().empty() && diag.masterClockID.empty();
    };
    CHECK(describesNobody());

    const Message box = announce(kBoxClockId, 6, 128, 128, 0, 0x21);
    deliverMaster(slave, box);
    CHECK_FALSE(describesNobody());
    CHECK(slave.getClockAccuracy() == 0x21);

    // From 255 steps away it is no master (sec 9.3.2.5), and there is no other.
    deliverGeneral(slave, relayedBy(box, kBoxClockId, 255));
    CHECK(describesNobody());
}

TEST_CASE("Whoever takes the measurements is told when their master is gone") {
    // Measurements come with each Sync, and a master that is gone sends none:
    // without this the consumer keeps its lock at the last offset for ever.
    PTPSlave slave(boxFacingConfig());
    std::vector<PTPMeasurement> taken;
    slave.setMeasurementCallback([&](const PTPMeasurement& m) {
        taken.push_back(m);
        (void)slave.getGrandmasterID();  // must not find a mutex held
    });

    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    CHECK(taken.empty());
    for (uint16_t i = 1; i <= 8; ++i) {
        deliverSyncPair(slave, kBoxClockId, i, i * 1000000000ULL, i * 1000000000ULL + 5000);
    }
    REQUIRE(slave.isLocked());
    REQUIRE(taken.size() == 8);
    CHECK(taken.back().valid);
    CHECK(taken.back().offsetFromMasterNs == 5000);

    // Replaced by a better one.
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    REQUIRE(taken.size() == 9);
    CHECK_FALSE(taken.back().valid);
    CHECK(taken.back().offsetFromMasterNs == 0);
    CHECK_FALSE(slave.isLocked());

    // Lost altogether, both of them no longer usable: once, not at each
    // Announce that finds nobody.
    deliverSyncPair(slave, kOtherClockId, 1, 9000000000ULL, 9000005000ULL);
    REQUIRE(taken.back().valid);
    constexpr ClockId kRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    deliverGeneral(slave, relayedBy(announce(kBoxClockId, kClockClassFree), kBoxClockId, 255));
    deliverGeneral(slave, relayedBy(announce(kOtherClockId, kClockClassLocked), kOtherClockId, 255));
    CHECK_FALSE(taken.back().valid);
    CHECK(taken.back().clockClass == 255);
    CHECK(taken.back().clockAccuracy == 0xFE);
    CHECK(taken.size() == 11);
    deliverGeneral(slave, announce(kRelay, kClockClassFree));
    CHECK(taken.size() == 11);
}

TEST_CASE("The parent is known by its newest Announce, better or worse") {
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, 6, 128, 128, 0, 0x21));
    REQUIRE(slave.getClockClass() == 6);

    // The box loses its reference and says so. Alone, it is still the parent.
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    CHECK(slave.getClockClass() == kClockClassFree);
    CHECK(slave.getClockAccuracy() == kAccuracyUnknown);
    CHECK(diagnosticsOf(slave).clockClass == kClockClassFree);
    const std::string box = slave.getGrandmasterID();

    // It gets it back, and another clock loses to it.
    deliverMaster(slave, announce(kBoxClockId, 6, 128, 128, 0, 0x21));
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK(slave.getGrandmasterID() == box);

    // The next time the other one is already known, and is taken at once.
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    CHECK(slave.getClockClass() == kClockClassLocked);
    CHECK(slave.getGrandmasterID() != box);
}

TEST_CASE("Another grandmaster behind the same parent is another clock") {
    // The relay stays, what it relays changes: nothing measured against the
    // first grandmaster says anything about the second.
    constexpr ClockId kRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, relayedBy(announce(kBoxClockId, kClockClassLocked), kRelay, 1));
    deliverSyncPair(slave, kRelay, 1, 1000000000ULL, 1000008000ULL);
    REQUIRE(slave.getOffsetNs() == 8000);

    deliverMaster(slave, relayedBy(announce(kOtherClockId, kClockClassLocked), kRelay, 1));
    CHECK(slave.getOffsetNs() == 0);
    deliverSyncPair(slave, kRelay, 2, 2000000000ULL, 2000002000ULL);
    CHECK(slave.getOffsetNs() == 2000);
}

TEST_CASE("Stale news of the same grandmaster does not win by its quality") {
    // sec 9.3.4: two paths to one grandmaster are compared by distance. The
    // parent, one step away, relays that the class went from 6 to 248; the
    // path two steps away still says 6.
    constexpr std::array<uint8_t, 8> kNearRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    constexpr std::array<uint8_t, 8> kFarRelay{0x08, 0, 0, 0xFF, 0xFE, 0, 0, 2};
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, relayedBy(announce(kBoxClockId, 6), kNearRelay, 1));
    deliverMaster(slave, relayedBy(announce(kBoxClockId, 6), kFarRelay, 2));
    deliverMaster(slave, relayedBy(announce(kBoxClockId, kClockClassFree), kNearRelay, 1));
    deliverMaster(slave, relayedBy(announce(kBoxClockId, 6), kFarRelay, 2));
    CHECK(slave.getClockClass() == kClockClassFree);

    // The near relay is the parent still: its Sync counts, the far one's not.
    deliverSyncPair(slave, kFarRelay, 1, 1000000000ULL, 1000009000ULL);
    CHECK(slave.getOffsetNs() == 0);
    deliverSyncPair(slave, kNearRelay, 1, 1000000000ULL, 1000003000ULL);
    CHECK(slave.getOffsetNs() == 3000);

    // Another grandmaster is compared with what the parent says now.
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK(slave.getClockClass() == kClockClassLocked);
}

TEST_CASE("A one-step Sync's correctionField is added to its timestamp") {
    // sec 11.2: offset = t2 - originTimestamp - meanPathDelay - correction.
    PTPSlaveConfig config = boxFacingConfig();
    config.twoStepOnly = false;

    for (const int64_t correction : {int64_t{1500}, int64_t{-1500}}) {
        CAPTURE(correction);
        PTPSlave slave(config);
        deliverMaster(slave, announce(kBoxClockId, kClockClassLocked));
        std::vector<uint8_t> message = sync(kBoxClockId, 7, -3, /*twoStep=*/false);
        writeTimestamp(message, 1000000000ULL);
        deliverEvent(slave, corrected(message, correction), 1000005000ULL);
        CHECK(slave.getOffsetNs() == 5000 - correction);
    }
}

TEST_CASE("A two-step pair adds both corrections, whatever their sign") {
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassLocked));
    deliverEvent(slave, corrected(sync(kBoxClockId, 7), -4000), 1000005000ULL);
    deliverGeneral(slave, corrected(followUp(kBoxClockId, 7, 1000000000ULL), 1000));
    CHECK(slave.getOffsetNs() == 5000 + 3000);
}

TEST_CASE("Without a complete Sync of the parent there is no Delay_Req") {
    // Nor is the clock read for one: it is read once, for a request that goes.
    int timesRead = 0;
    const auto now = [&timesRead]() -> uint64_t {
        ++timesRead;
        return 1500000000ULL;
    };
    PTPSlave slave(boxFacingConfig());
    CHECK_FALSE(slave.beginDelayReq(now).has_value());
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    deliverEvent(slave, sync(kBoxClockId, 1), 1000005000ULL);
    CHECK_FALSE(slave.beginDelayReq(now).has_value());
    CHECK(timesRead == 0);
    deliverGeneral(slave, followUp(kBoxClockId, 1, 1000000000ULL));
    const auto request = slave.beginDelayReq(now);
    REQUIRE(request.has_value());
    CHECK(timesRead == 1);

    // From this port, and with the sequence its answer has to carry.
    CHECK(Message(request->begin(), request->end()) == delayReq(ClockId{}, 1));

    // The Sync of a parent that has been replaced is nobody's.
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK_FALSE(slave.beginDelayReq(now).has_value());
}

TEST_CASE("The Delay_Resp's correctionField comes off the path delay") {
    // sec 11.3.2. The request spent `residence` inside a transparent clock,
    // which wrote it in the correctionField: t4 is that much later and the
    // cable is no longer for it. A negative one is a correction as well.
    for (const int64_t residence : {int64_t{400000}, int64_t{-600}}) {
        CAPTURE(residence);
        PTPSlave slave(boxFacingConfig());
        const uint64_t t3 = askedOver(slave, 1000);
        const uint64_t t4 = t3 + static_cast<uint64_t>(1000 + residence);
        deliverGeneral(slave, corrected(delayResp(kBoxClockId, 1, t4, slave.getPortIdentity()),
                                        residence));
        CHECK(slave.getMeanPathDelayNs() == 1000);
    }
}

TEST_CASE("The delay is the mean of the two ways, however far the master is") {
    // One way 3000, the other -1000: a master 2000 behind, over 1000.
    PTPSlave slave(boxFacingConfig());
    const uint64_t t3 = askedOver(slave, 3000);
    deliverGeneral(slave, delayResp(kBoxClockId, 1, t3 - 1000, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 1000);

    // A request answered centuries after the Sync before it: each way fits in
    // 64 bits and their sum does not.
    constexpr uint64_t kCenturies = 6000000000000000000ULL;
    PTPSlave far(boxFacingConfig());
    deliverMaster(far, announce(kBoxClockId, kClockClassFree));
    deliverSyncPair(far, kBoxClockId, 1, 1000000000ULL, 1000000000ULL + kCenturies);
    REQUIRE(far.beginDelayReq([] { return 2000000000ULL; }).has_value());
    deliverGeneral(far, delayResp(kBoxClockId, 1, 2000000000ULL + kCenturies,
                                  far.getPortIdentity()));
    CHECK(far.getMeanPathDelayNs() == static_cast<int64_t>(kCenturies));
}

TEST_CASE("The delay is measured once per answer and the offset follows every Sync") {
    PTPSlave slave(boxFacingConfig());
    const uint64_t t3 = askedOver(slave, 1000);
    const Message answer = delayResp(kBoxClockId, 1, t3 + 1000, slave.getPortIdentity());
    deliverGeneral(slave, answer);
    REQUIRE(slave.getMeanPathDelayNs() == 1000);

    // The master moves by 500, and nothing has been asked since. Eight Syncs,
    // which is all the offset filter remembers.
    for (uint16_t i = 2; i < 10; ++i) {
        const uint64_t t1 = i * 1000000000ULL;
        deliverSyncPair(slave, kBoxClockId, i, t1, t1 + 1500);
    }
    CHECK(slave.getOffsetNs() == 500);
    CHECK(slave.getMeanPathDelayNs() == 1000);

    // The same answer again, with another time in it, answers nothing.
    deliverGeneral(slave, delayResp(kBoxClockId, 1, t3 + 9000, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 1000);
}

TEST_CASE("The answer is measured with the Sync before the request") {
    // sec 11.3.2. One that arrives between the request and its answer, from a
    // master that has moved, does not enter the delay.
    PTPSlave slave(boxFacingConfig());
    const uint64_t t3 = askedOver(slave, 1000);
    deliverSyncPair(slave, kBoxClockId, 2, 9000000000ULL, 9000007000ULL);
    deliverGeneral(slave, delayResp(kBoxClockId, 1, t3 + 1000, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 1000);
}

TEST_CASE("Only the parent's Delay_Resp is an answer") {
    // The Delay_Req is multicast: another master hears it too and answers
    // with the same sequence and the same requester.
    PTPSlave slave(boxFacingConfig());
    const uint64_t t3 = askedOver(slave, 1000);
    deliverGeneral(slave, delayResp(kOtherClockId, 1, t3 + 900000, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 0);

    // Nor is one that is wrong about its own length or time, or that answers
    // another request or another port.
    const Message good = delayResp(kBoxClockId, 1, t3 + 1000, slave.getPortIdentity());
    deliverGeneral(slave, withLength(good, 53));
    deliverGeneral(slave, withLength(good, 55));
    deliverGeneral(slave, withNanoseconds(good, 1000000000U));
    deliverGeneral(slave, delayResp(kBoxClockId, 2, t3 + 1000, slave.getPortIdentity()));
    PTPPortIdentity another = slave.getPortIdentity();
    ++another.portNumber;
    deliverGeneral(slave, delayResp(kBoxClockId, 1, t3 + 1000, another));
    CHECK(slave.getMeanPathDelayNs() == 0);

    // None of them used up the request.
    deliverGeneral(slave, good);
    CHECK(slave.getMeanPathDelayNs() == 1000);
}

TEST_CASE("A message that is wrong about its length or its time is dropped") {
    const std::vector<uint8_t> goodAnnounce = announce(kBoxClockId, kClockClassLocked);
    const std::vector<uint8_t> goodSync = sync(kBoxClockId, 7);
    const std::vector<uint8_t> goodFollowUp = followUp(kBoxClockId, 7, 1000000000ULL);

    // sec 13.3.2.4: below the type's own length, and above what arrived.
    // sec 5.3.3: nanoseconds is always less than 10^9.
    const auto spoilt = [](const std::vector<uint8_t>& good) {
        return std::vector<std::vector<uint8_t>>{
            withLength(good, good.size() - 1), withLength(good, 0),
            withLength(good, good.size() + 1), withNanoseconds(good, 1000000000U),
            withNanoseconds(good, 0xFFFFFFFFU)};
    };

    PTPSlave slave(boxFacingConfig());
    for (const auto& bad : spoilt(goodAnnounce)) deliverGeneral(slave, bad);
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
    // Dropped, and counted: otherwise they look like a segment with nobody.
    CHECK(slave.getMalformedCount() == 5);
    deliverMaster(slave, padded(goodAnnounce));
    REQUIRE(diagnosticsOf(slave).isConnected);

    for (const auto& bad : spoilt(goodSync)) deliverEvent(slave, bad, 1000005000ULL);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 0);
    deliverEvent(slave, padded(goodSync), 1000005000ULL);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 1);

    for (const auto& bad : spoilt(goodFollowUp)) deliverGeneral(slave, bad);
    CHECK(diagnosticsOf(slave).followUpMessagesReceived == 0);
    CHECK(slave.getOffsetNs() == 0);
    deliverGeneral(slave, padded(goodFollowUp));
    CHECK(slave.getOffsetNs() == 5000);
    CHECK(slave.getMalformedCount() == 15);

    // A Management message is nothing this slave reads, and nothing wrong. Nor
    // is version 1 of the protocol, nor what happens in another domain.
    deliverGeneral(slave, commonHeader(0x0D, 48, 4, 1, kBoxClockId));
    deliverEvent(slave, version1Sync(), 1000005000ULL);
    deliverEvent(slave, inDomain(version1Sync(), 0), 1000005000ULL);
    deliverGeneral(slave, inDomain(withLength(goodAnnounce, 63), 9));
    CHECK(slave.getMalformedCount() == 15);
}

TEST_CASE("The offset of a master counting from zero fits in its average") {
    // 1.7e18 ns apart, which is where a clock that never learnt the date and
    // this machine are. Eight of those overflow 64 bits.
    PTPSlave slave(boxFacingConfig());
    deliverMaster(slave, announce(kBoxClockId, kClockClassFree));
    const uint64_t apart = 1700000000000000000ULL;
    for (uint16_t i = 1; i <= 8; ++i) {
        deliverSyncPair(slave, kBoxClockId, i, i * 1000000000ULL, i * 1000000000ULL + apart);
    }
    CHECK(slave.getOffsetNs() == static_cast<int64_t>(apart));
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

TEST_CASE("Each message is only taken on the port that carries it") {
    // IEEE 1588-2008 Table 15: Sync is an event message and Announce a
    // general one. A Sync arriving on 320 has no usable timestamp behind it,
    // and an Announce on 319 is not this profile's traffic.
    PTPSlave slave(boxFacingConfig());
    deliverEvent(slave, announce(kBoxClockId, kClockClassLocked), 1000000000ULL);
    CHECK_FALSE(diagnosticsOf(slave).isConnected);

    deliverGeneral(slave, sync(kBoxClockId, 7));
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 0);
}
