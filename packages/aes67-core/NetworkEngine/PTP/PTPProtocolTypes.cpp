//
// PTPProtocolTypes.cpp
// AES67 core
// The two members of PTPClockIdentity that are not one line, and the checks
// and the correctionField arithmetic every receiver shares.
//
// They were in the macOS driver's PTPSlave.cpp, which is where the type was
// first used. The type itself is declared here in the core, so every other
// implementation that includes the header -- the Linux grandmaster among them
// -- was linking against a definition that lived in a package it does not
// depend on. Moving them here is what makes the header usable by anybody who
// includes it.
//
#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <algorithm>
#include <iomanip>
#include <sstream>

namespace AES67 {

namespace {

/// The octets a message of this type has at least (IEEE 1588-2008 sec 13.5 to
/// 13.11), or 0 for a type nothing here reads.
size_t ptpMinimumMessageLength(PTPMessageType type) {
    switch (type) {
        case PTPMessageType::Sync:
        case PTPMessageType::Delay_Req:
        case PTPMessageType::Follow_Up:
            return 44;
        case PTPMessageType::Delay_Resp:
        case PTPMessageType::Pdelay_Req:
        case PTPMessageType::Pdelay_Resp:
        case PTPMessageType::Pdelay_Resp_FU:
            return 54;
        case PTPMessageType::Announce:
            return 64;
        default:
            return 0;
    }
}

}  // namespace

std::string PTPClockIdentity::toString() const {
    std::ostringstream oss;
    for (size_t i = 0; i < 8; ++i) {
        if (i > 0) oss << ':';
        oss << std::hex << std::setw(2) << std::setfill('0')
            << static_cast<int>(id[i]);
    }
    return oss.str();
}

PTPClockIdentity PTPClockIdentity::fromMAC(const uint8_t mac[6]) {
    PTPClockIdentity cid;
    // EUI-48 to EUI-64 conversion (insert FF:FE in the middle)
    cid.id[0] = mac[0];
    cid.id[1] = mac[1];
    cid.id[2] = mac[2];
    cid.id[3] = 0xFF;
    cid.id[4] = 0xFE;
    cid.id[5] = mac[3];
    cid.id[6] = mac[4];
    cid.id[7] = mac[5];
    return cid;
}

PTPHeader ptpReadHeader(const uint8_t* message) {
    const auto read16 = [message](size_t at) {
        return static_cast<uint16_t>((message[at] << 8) | message[at + 1]);
    };
    PTPHeader header{};
    header.transportAndType = message[0];
    header.versionPTP = message[1] & 0x0F;
    header.messageLength = read16(2);
    header.domainNumber = message[4];
    header.reserved1 = message[5];
    header.flagField = read16(6);
    header.correctionField = ptpReadCorrectionField(message);
    header.reserved2 = (static_cast<uint32_t>(read16(16)) << 16) | read16(18);
    std::copy_n(message + 20, 8, header.sourcePortIdentity.clockIdentity.id.begin());
    header.sourcePortIdentity.portNumber = read16(28);
    header.sequenceId = read16(30);
    header.controlField = message[32];
    header.logMessageInterval = static_cast<int8_t>(message[33]);
    return header;
}

PTPMessageCheck ptpCheckMessage(const uint8_t* data, size_t datagramLength) {
    constexpr size_t kUpToMessageLength = 4;
    constexpr uint8_t kVersion = 2;
    if (data == nullptr || datagramLength < kUpToMessageLength) return PTPMessageCheck::Malformed;

    const size_t minimum =
        ptpMinimumMessageLength(static_cast<PTPMessageType>(data[0] & 0x0F));
    if ((data[1] & 0x0F) != kVersion || minimum == 0) return PTPMessageCheck::NotOurs;

    const size_t messageLength = (static_cast<size_t>(data[2]) << 8) | data[3];
    if (messageLength < minimum || messageLength > datagramLength) {
        return PTPMessageCheck::Malformed;
    }

    // The nanoseconds of the Timestamp at octet 34, after six of seconds.
    const uint32_t nanoseconds = (static_cast<uint32_t>(data[40]) << 24) |
                                 (static_cast<uint32_t>(data[41]) << 16) |
                                 (static_cast<uint32_t>(data[42]) << 8) |
                                 static_cast<uint32_t>(data[43]);
    return nanoseconds < 1000000000U ? PTPMessageCheck::Ok : PTPMessageCheck::Malformed;
}

bool ptpIsForMasterOf(uint8_t ourMajorSdoId, PTPMessageType type, uint8_t majorSdoId) {
    return majorSdoId == ourMajorSdoId ||
           (ourMajorSdoId == 0 && majorSdoId == 1 && type == PTPMessageType::Delay_Req);
}

// Through uint64_t in both directions: shifting a negative int64_t left is
// undefined before C++20, and half of all corrections are negative.
int64_t ptpReadCorrectionField(const uint8_t* message) {
    uint64_t bits = 0;
    for (size_t i = 0; i < 8; ++i) bits = (bits << 8) | message[8 + i];
    return static_cast<int64_t>(bits);
}

void ptpWriteCorrectionField(uint8_t* message, int64_t correctionField) {
    uint64_t bits = static_cast<uint64_t>(correctionField);
    for (size_t i = 0; i < 8; ++i) {
        message[15 - i] = static_cast<uint8_t>(bits & 0xFF);
        bits >>= 8;
    }
}

int64_t ptpCorrectionToNanoseconds(int64_t first, int64_t second) {
    const int64_t fractions = (first & 0xFFFF) + (second & 0xFFFF);
    return (first >> 16) + (second >> 16) + (fractions >> 16);
}

}  // namespace AES67
