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

#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPSlave.h"

#include <array>
#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace AES67;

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
constexpr uint8_t kAccuracyUnknown = 0xFE;   // what the box leaves it at
constexpr uint16_t kVarianceUnknown = 0xFFFF;
constexpr uint8_t kTimeSourceInternal = 0xA0;

/// The common header, exactly as PTPBase::initPTPMessage writes it.
std::vector<uint8_t> commonHeader(uint8_t messageType, uint16_t size, uint8_t control,
                                  uint16_t sequenceId,
                                  const std::array<uint8_t, 8>& clockId,
                                  uint8_t domain = 0, uint8_t majorSdoId = 0) {
    std::vector<uint8_t> buf(size, 0);
    buf[0] = static_cast<uint8_t>((majorSdoId << 4) | messageType);
    buf[1] = 2;                                        // versionPTP
    buf[2] = static_cast<uint8_t>((size >> 8) & 0xFF);
    buf[3] = static_cast<uint8_t>(size & 0xFF);
    buf[4] = domain;
    for (size_t i = 0; i < clockId.size(); ++i) buf[20 + i] = clockId[i];
    buf[28] = 0;                                       // portNumber 1
    buf[29] = 1;
    buf[30] = static_cast<uint8_t>((sequenceId >> 8) & 0xFF);
    buf[31] = static_cast<uint8_t>(sequenceId & 0xFF);
    buf[32] = control;
    buf[33] = 0x7F;                                    // overwritten per message
    return buf;
}

/// PTPBase::timespecToBuffer: six bytes of seconds, four of nanoseconds,
/// from byte 34.
void writeTimestamp(std::vector<uint8_t>& buf, uint64_t nanoseconds) {
    const uint64_t seconds = nanoseconds / 1000000000ULL;
    const uint32_t nanos = static_cast<uint32_t>(nanoseconds % 1000000000ULL);
    buf[34] = static_cast<uint8_t>((seconds >> 40) & 0xFF);
    buf[35] = static_cast<uint8_t>((seconds >> 32) & 0xFF);
    buf[36] = static_cast<uint8_t>((seconds >> 24) & 0xFF);
    buf[37] = static_cast<uint8_t>((seconds >> 16) & 0xFF);
    buf[38] = static_cast<uint8_t>((seconds >> 8) & 0xFF);
    buf[39] = static_cast<uint8_t>(seconds & 0xFF);
    buf[40] = static_cast<uint8_t>((nanos >> 24) & 0xFF);
    buf[41] = static_cast<uint8_t>((nanos >> 16) & 0xFF);
    buf[42] = static_cast<uint8_t>((nanos >> 8) & 0xFF);
    buf[43] = static_cast<uint8_t>(nanos & 0xFF);
}

/// PTPBase::announceMessage.
std::vector<uint8_t> announce(const std::array<uint8_t, 8>& clockId, uint8_t clockClass,
                              uint8_t priority1 = 128, uint8_t priority2 = 128,
                              int8_t logAnnounceInterval = 0,
                              uint8_t accuracy = kAccuracyUnknown,
                              uint16_t variance = kVarianceUnknown,
                              uint16_t sequenceId = 1, uint8_t majorSdoId = 0) {
    std::vector<uint8_t> buf = commonHeader(11, 64, 5, sequenceId, clockId, 0, majorSdoId);
    // flagField octet 1: PTPTimescale set, currentUtcOffsetValid clear -- the
    // box has frequency and an edge per second but no traceable absolute
    // time, and says so.
    buf[7] = 0x08;
    buf[33] = static_cast<uint8_t>(logAnnounceInterval);
    buf[44] = 0;                                       // currentUtcOffset 37
    buf[45] = 37;
    buf[47] = priority1;
    buf[48] = clockClass;
    buf[49] = accuracy;
    buf[50] = static_cast<uint8_t>((variance >> 8) & 0xFF);
    buf[51] = static_cast<uint8_t>(variance & 0xFF);
    buf[52] = priority2;
    for (size_t i = 0; i < clockId.size(); ++i) buf[53 + i] = clockId[i];
    buf[63] = kTimeSourceInternal;
    return buf;
}

/// PTPBase::syncMessage. Two-step: the flag is set and the timestamp in the
/// Sync itself stays zero, the real t1 arriving in the Follow_Up.
std::vector<uint8_t> sync(const std::array<uint8_t, 8>& clockId, uint16_t sequenceId,
                          int8_t logSyncInterval = -3, bool twoStep = true) {
    std::vector<uint8_t> buf = commonHeader(0, 44, 0, sequenceId, clockId);
    buf[6] = twoStep ? 2 : 0;
    buf[33] = static_cast<uint8_t>(logSyncInterval);
    return buf;
}

/// PTPBase::followUpMessage.
std::vector<uint8_t> followUp(const std::array<uint8_t, 8>& clockId, uint16_t sequenceId,
                              uint64_t t1Ns, int8_t logSyncInterval = -3) {
    std::vector<uint8_t> buf = commonHeader(8, 44, 2, sequenceId, clockId);
    buf[33] = static_cast<uint8_t>(logSyncInterval);
    writeTimestamp(buf, t1Ns);
    return buf;
}

/// PTPBase::delayResponseMessage. logMinDelayReqInterval is 0 there, which
/// is one Delay_Req per second.
std::vector<uint8_t> delayResp(const std::array<uint8_t, 8>& clockId, uint16_t sequenceId,
                               uint64_t t4Ns, const PTPPortIdentity& requesting) {
    std::vector<uint8_t> buf = commonHeader(9, 54, 3, sequenceId, clockId);
    buf[33] = 0;
    writeTimestamp(buf, t4Ns);
    for (int i = 0; i < 8; ++i) buf[44 + i] = requesting.clockIdentity.id[i];
    buf[52] = static_cast<uint8_t>((requesting.portNumber >> 8) & 0xFF);
    buf[53] = static_cast<uint8_t>(requesting.portNumber & 0xFF);
    return buf;
}

void deliverGeneral(PTPSlave& slave, const std::vector<uint8_t>& msg) {
    slave.deliverMessage(msg.data(), msg.size(), 0, false);
}

void deliverEvent(PTPSlave& slave, const std::vector<uint8_t>& msg, uint64_t receiveTimeNs) {
    slave.deliverMessage(msg.data(), msg.size(), receiveTimeNs, true);
}

PTPSlaveConfig boxFacingConfig() {
    PTPSlaveConfig config;
    config.domain = 0;              // the box's every profile is domain 0
    config.interfaceName = "lo0";   // never opened: nothing here calls start()
    return config;
}

/// One line of the fixture t41-ptp's host build generates: the message it
/// sent, and whether it went out on the event socket.
using AES67::Testing::EmittedMessage;
using AES67::Testing::firstNamed;

/// Missing is not fatal here: this suite checks a subset and says so when
/// there is nothing to check against.
std::vector<EmittedMessage> generatedFixture() {
    return AES67::Testing::readEmittedFixture(T41_FIXTURE_PATH);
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

/// The same message sent by another port of the same clock.
std::vector<uint8_t> fromPort(std::vector<uint8_t> message, uint8_t portNumber) {
    message[29] = portNumber;
    return message;
}

/// The same Announce relayed by a boundary clock: another sender, the same
/// grandmaster, `steps` away.
std::vector<uint8_t> relayedBy(std::vector<uint8_t> message,
                               const std::array<uint8_t, 8>& relay, uint8_t steps) {
    for (size_t i = 0; i < relay.size(); ++i) message[20 + i] = relay[i];
    message[62] = steps;
    return message;
}

/// correctionField, bytes 8 to 15, in whole nanoseconds.
std::vector<uint8_t> corrected(std::vector<uint8_t> message, int64_t nanoseconds) {
    uint64_t bits = static_cast<uint64_t>(nanoseconds * 65536);
    for (size_t i = 0; i < 8; ++i) {
        message[15 - i] = static_cast<uint8_t>(bits & 0xFF);
        bits >>= 8;
    }
    return message;
}

/// One Sync and its Follow_Up from one port.
void deliverSyncPair(PTPSlave& slave, const std::array<uint8_t, 8>& clockId,
                     uint16_t sequenceId, uint64_t t1Ns, uint64_t t2Ns,
                     uint8_t portNumber = 1) {
    deliverEvent(slave, fromPort(sync(clockId, sequenceId), portNumber), t2Ns);
    deliverGeneral(slave, fromPort(followUp(clockId, sequenceId, t1Ns), portNumber));
}

/// The three ways a message can be wrong about itself, and one in which it
/// is not: octets after messageLength are padding.
std::vector<uint8_t> withLength(std::vector<uint8_t> message, size_t length) {
    message[2] = static_cast<uint8_t>((length >> 8) & 0xFF);
    message[3] = static_cast<uint8_t>(length & 0xFF);
    return message;
}

std::vector<uint8_t> withNanoseconds(std::vector<uint8_t> message, uint32_t nanoseconds) {
    message[40] = static_cast<uint8_t>((nanoseconds >> 24) & 0xFF);
    message[41] = static_cast<uint8_t>((nanoseconds >> 16) & 0xFF);
    message[42] = static_cast<uint8_t>((nanoseconds >> 8) & 0xFF);
    message[43] = static_cast<uint8_t>(nanoseconds & 0xFF);
    return message;
}

std::vector<uint8_t> padded(std::vector<uint8_t> message) {
    message.insert(message.end(), 6, 0xEE);
    return message;
}

} // namespace

TEST_CASE("The box's Announce is taken, and its interval with it") {
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, kClockClassFree));

    const PTPDiagnostics diag = diagnosticsOf(slave);
    CHECK(diag.isConnected);
    CHECK(diag.announceMessagesReceived == 1);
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
    deliverGeneral(slave, announce(kBoxClockId, kClockClassFree));
    CHECK(diagnosticsOf(slave).isConnected);
}

TEST_CASE("Between two boxes, the locked one wins") {
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, kClockClassFree));
    deliverGeneral(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK(slave.getClockClass() == kClockClassLocked);

    // And the standby profile stays out of the way: priority1 200 loses to
    // 128 whatever its clockClass says.
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked, 200));
    CHECK(slave.getClockClass() == kClockClassLocked);
    CHECK(diagnosticsOf(slave).masterClockID != "");
}

TEST_CASE("Two masters alike but for the accuracy are told apart") {
    // The dataset comparison reaches clockAccuracy before priority2. Only
    // priority1, clockClass and priority2 were compared until 2026-09-03,
    // so this pair used to come out equal and the first one heard kept the
    // port whatever the second one was worth.
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked, 128, 128, 0,
                                   kAccuracyUnknown));
    deliverGeneral(slave, announce(kOtherClockId, kClockClassLocked, 128, 128, 0,
                                   0x21 /* within 100 ns */));
    CHECK(diagnosticsOf(slave).clockAccuracy == 0x21);
}

TEST_CASE("Sync and Follow_Up carry the offset") {
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked));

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
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked));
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
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked));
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
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked, 128, 128, 0,
                                   kAccuracyUnknown, kVarianceUnknown, 1,
                                   /*majorSdoId=*/1));

    CHECK(slave.getSdoIdMismatchCount() == 1);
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
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked));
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

TEST_CASE("A new master's offset is not averaged with the last one's") {
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, kClockClassFree));
    deliverSyncPair(slave, kBoxClockId, 1, 1000000000ULL, 1000008000ULL);
    // The Sync of the old master is left without its Follow_Up.
    deliverEvent(slave, sync(kBoxClockId, 2), 2000008000ULL);

    deliverGeneral(slave, announce(kOtherClockId, kClockClassLocked));
    deliverGeneral(slave, followUp(kBoxClockId, 2, 2000000000ULL));
    deliverSyncPair(slave, kOtherClockId, 5, 3000000000ULL, 3000002000ULL);
    CHECK(slave.getOffsetNs() == 2000);
}

TEST_CASE("The parent is known by its newest Announce, better or worse") {
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, 6, 128, 128, 0, 0x21));
    deliverGeneral(slave, announce(kOtherClockId, kClockClassLocked));
    REQUIRE(slave.getClockClass() == 6);

    // The box loses its reference and says so. It is still the parent.
    deliverGeneral(slave, announce(kBoxClockId, kClockClassFree));
    CHECK(slave.getClockClass() == kClockClassFree);
    CHECK(slave.getClockAccuracy() == kAccuracyUnknown);
    CHECK(diagnosticsOf(slave).clockClass == kClockClassFree);
    const std::string box = slave.getGrandmasterID();

    // And the clock that lost to it a moment ago wins with its next Announce.
    deliverGeneral(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK(slave.getClockClass() == kClockClassLocked);
    CHECK(slave.getGrandmasterID() != box);
}

TEST_CASE("Stale news of the same grandmaster does not win by its quality") {
    // sec 9.3.4: two paths to one grandmaster are compared by distance. The
    // parent, one step away, relays that the class went from 6 to 248; the
    // path two steps away still says 6.
    constexpr std::array<uint8_t, 8> kNearRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    constexpr std::array<uint8_t, 8> kFarRelay{0x08, 0, 0, 0xFF, 0xFE, 0, 0, 2};
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, relayedBy(announce(kBoxClockId, 6), kNearRelay, 1));
    deliverGeneral(slave, relayedBy(announce(kBoxClockId, 6), kFarRelay, 2));
    deliverGeneral(slave, relayedBy(announce(kBoxClockId, kClockClassFree), kNearRelay, 1));
    deliverGeneral(slave, relayedBy(announce(kBoxClockId, 6), kFarRelay, 2));
    CHECK(slave.getClockClass() == kClockClassFree);

    // The near relay is the parent still: its Sync counts, the far one's not.
    deliverSyncPair(slave, kFarRelay, 1, 1000000000ULL, 1000009000ULL);
    CHECK(slave.getOffsetNs() == 0);
    deliverSyncPair(slave, kNearRelay, 1, 1000000000ULL, 1000003000ULL);
    CHECK(slave.getOffsetNs() == 3000);

    // Another grandmaster is compared with what the parent says now.
    deliverGeneral(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK(slave.getClockClass() == kClockClassLocked);
}

TEST_CASE("A one-step Sync's correctionField is added to its timestamp") {
    // sec 11.2: offset = t2 - originTimestamp - meanPathDelay - correction.
    PTPSlaveConfig config = boxFacingConfig();
    config.twoStepOnly = false;

    for (const int64_t correction : {int64_t{1500}, int64_t{-1500}}) {
        CAPTURE(correction);
        PTPSlave slave(config);
        deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked));
        std::vector<uint8_t> message = sync(kBoxClockId, 7, -3, /*twoStep=*/false);
        writeTimestamp(message, 1000000000ULL);
        deliverEvent(slave, corrected(message, correction), 1000005000ULL);
        CHECK(slave.getOffsetNs() == 5000 - correction);
    }
}

TEST_CASE("A two-step pair adds both corrections, whatever their sign") {
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, kClockClassLocked));
    deliverEvent(slave, corrected(sync(kBoxClockId, 7), -4000), 1000005000ULL);
    deliverGeneral(slave, corrected(followUp(kBoxClockId, 7, 1000000000ULL), 1000));
    CHECK(slave.getOffsetNs() == 5000 + 3000);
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
    deliverGeneral(slave, padded(goodAnnounce));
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
}

TEST_CASE("The offset of a master counting from zero fits in its average") {
    // 1.7e18 ns apart, which is where a clock that never learnt the date and
    // this machine are. Eight of those overflow 64 bits.
    PTPSlave slave(boxFacingConfig());
    deliverGeneral(slave, announce(kBoxClockId, kClockClassFree));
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
