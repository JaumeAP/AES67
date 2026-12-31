//
// PtpMessages.h
// AES67 macOS Driver tests
// PTP messages written by hand, and their delivery to a slave without a
// network.
//
// Every byte is written where the AES67-MasterBox's library writes it
// (packages/t41-ptp/src/ptp/ptp-send.cpp). TestPTPMasterBoxInterop compares
// them with what that library really emits, so any suite that builds its
// traffic here is held to the same check.
//
#pragma once

#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPSlave.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace AES67::Testing {

using ClockId = std::array<uint8_t, 8>;
using Message = std::vector<uint8_t>;

constexpr uint8_t kAccuracyUnknown = 0xFE;   // what the box leaves it at
constexpr uint16_t kVarianceUnknown = 0xFFFF;
constexpr uint8_t kTimeSourceInternal = 0xA0;

/// The common header, exactly as PTPBase::initPTPMessage writes it.
inline Message commonHeader(uint8_t messageType, uint16_t size, uint8_t control,
                            uint16_t sequenceId, const ClockId& clockId, uint8_t domain = 0,
                            uint8_t majorSdoId = 0) {
    Message buf(size, 0);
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
inline void writeTimestamp(Message& buf, uint64_t nanoseconds) {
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
inline Message announce(const ClockId& clockId, uint8_t clockClass, uint8_t priority1 = 128,
                        uint8_t priority2 = 128, int8_t logAnnounceInterval = 0,
                        uint8_t accuracy = kAccuracyUnknown,
                        uint16_t variance = kVarianceUnknown, uint16_t sequenceId = 1,
                        uint8_t majorSdoId = 0) {
    Message buf = commonHeader(11, 64, 5, sequenceId, clockId, 0, majorSdoId);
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
inline Message sync(const ClockId& clockId, uint16_t sequenceId, int8_t logSyncInterval = -3,
                    bool twoStep = true) {
    Message buf = commonHeader(0, 44, 0, sequenceId, clockId);
    buf[6] = twoStep ? 2 : 0;
    buf[33] = static_cast<uint8_t>(logSyncInterval);
    return buf;
}

/// PTPBase::followUpMessage.
inline Message followUp(const ClockId& clockId, uint16_t sequenceId, uint64_t t1Ns,
                        int8_t logSyncInterval = -3) {
    Message buf = commonHeader(8, 44, 2, sequenceId, clockId);
    buf[33] = static_cast<uint8_t>(logSyncInterval);
    writeTimestamp(buf, t1Ns);
    return buf;
}

/// A slave's Delay_Req, its originTimestamp left at zero.
inline Message delayReq(const ClockId& clockId, uint16_t sequenceId) {
    return commonHeader(1, 44, 1, sequenceId, clockId);
}

/// PTPBase::delayResponseMessage. logMinDelayReqInterval is 0 there, which
/// is one Delay_Req per second.
inline Message delayResp(const ClockId& clockId, uint16_t sequenceId, uint64_t t4Ns,
                         const PTPPortIdentity& requesting, int8_t logMinDelayReqInterval = 0) {
    Message buf = commonHeader(9, 54, 3, sequenceId, clockId);
    buf[33] = static_cast<uint8_t>(logMinDelayReqInterval);
    writeTimestamp(buf, t4Ns);
    for (size_t i = 0; i < 8; ++i) buf[44 + i] = requesting.clockIdentity.id[i];
    buf[52] = static_cast<uint8_t>((requesting.portNumber >> 8) & 0xFF);
    buf[53] = static_cast<uint8_t>(requesting.portNumber & 0xFF);
    return buf;
}

/// The start of an IEEE 1588-2002 Sync: versionPTP 1, versionNetwork 1 and the
/// subdomain, which is a name. It shares the ports and the group with version 2.
inline Message version1Sync() {
    Message buf(124, 0);
    buf[1] = 1;
    buf[3] = 1;
    const char subdomain[] = "_DFLT";
    for (size_t i = 0; i < 5; ++i) buf[4 + i] = static_cast<uint8_t>(subdomain[i]);
    return buf;
}

/// The same message in another domain.
inline Message inDomain(Message message, uint8_t domain) {
    message[4] = domain;
    return message;
}

/// The same message sent by another port of the same clock.
inline Message fromPort(Message message, uint8_t portNumber) {
    message[29] = portNumber;
    return message;
}

/// The same Announce relayed by a boundary clock: another sender, the same
/// grandmaster, `steps` away.
inline Message relayedBy(Message message, const ClockId& relay, uint8_t steps) {
    for (size_t i = 0; i < relay.size(); ++i) message[20 + i] = relay[i];
    message[62] = steps;
    return message;
}

/// correctionField, bytes 8 to 15, in whole nanoseconds.
inline Message corrected(Message message, int64_t nanoseconds) {
    uint64_t bits = static_cast<uint64_t>(nanoseconds * 65536);
    for (size_t i = 0; i < 8; ++i) {
        message[15 - i] = static_cast<uint8_t>(bits & 0xFF);
        bits >>= 8;
    }
    return message;
}

/// messageLength, whatever the message really measures.
inline Message withLength(Message message, size_t length) {
    message[2] = static_cast<uint8_t>((length >> 8) & 0xFF);
    message[3] = static_cast<uint8_t>(length & 0xFF);
    return message;
}

/// The nanoseconds of the timestamp, out of range included.
inline Message withNanoseconds(Message message, uint32_t nanoseconds) {
    message[40] = static_cast<uint8_t>((nanoseconds >> 24) & 0xFF);
    message[41] = static_cast<uint8_t>((nanoseconds >> 16) & 0xFF);
    message[42] = static_cast<uint8_t>((nanoseconds >> 8) & 0xFF);
    message[43] = static_cast<uint8_t>(nanoseconds & 0xFF);
    return message;
}

/// Octets after messageLength, which are legal and belong to nobody.
inline Message padded(Message message) {
    message.insert(message.end(), 6, 0xEE);
    return message;
}

inline void deliverGeneral(PTPSlave& slave, const Message& msg) {
    slave.deliverMessage(msg.data(), msg.size(), 0, false);
}

inline void deliverEvent(PTPSlave& slave, const Message& msg, uint64_t receiveTimeNs) {
    slave.deliverMessage(msg.data(), msg.size(), receiveTimeNs, true);
}

/// The two Announces it takes to be a master (IEEE 1588-2008 sec 9.3.2.5).
inline void deliverMaster(PTPSlave& slave, const Message& announcement) {
    deliverGeneral(slave, announcement);
    deliverGeneral(slave, announcement);
}

/// One Sync and its Follow_Up from one port: left at t1, arrived at t2.
inline void deliverSyncPair(PTPSlave& slave, const ClockId& clockId, uint16_t sequenceId,
                            uint64_t t1Ns, uint64_t t2Ns, uint8_t portNumber = 1) {
    deliverEvent(slave, fromPort(sync(clockId, sequenceId), portNumber), t2Ns);
    deliverGeneral(slave, fromPort(followUp(clockId, sequenceId, t1Ns), portNumber));
}

inline PTPDiagnostics diagnosticsOf(const PTPSlave& slave) {
    PTPDiagnostics diag;
    slave.updateDiagnostics(diag);
    return diag;
}

}  // namespace AES67::Testing
