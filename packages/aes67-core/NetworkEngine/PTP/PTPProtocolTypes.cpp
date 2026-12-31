//
// PTPProtocolTypes.cpp
// AES67 core
// The two members of PTPClockIdentity that are not one line, and the checks,
// the correctionField arithmetic and the parsers every receiver shares.
//
// They were in the macOS driver's PTPSlave.cpp, which is where the type was
// first used. The type itself is declared here in the core, so every other
// implementation that includes the header -- the Linux grandmaster among them
// -- was linking against a definition that lived in a package it does not
// depend on. Moving them here is what makes the header usable by anybody who
// includes it.
//
#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <iomanip>
#include <sstream>

namespace AES67 {

namespace {

/// The octets of the common header (sec 13.3).
constexpr size_t kPTPHeaderSize = 34;
/// versionPTP of IEEE 1588-2008, the low nibble of octet 1.
constexpr uint8_t kPTPVersion = 2;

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

PTPMessageCheck ptpCheckMessage(const uint8_t* data, size_t datagramLength) {
    constexpr size_t kUpToMessageLength = 4;
    if (data == nullptr || datagramLength < kUpToMessageLength) return PTPMessageCheck::Malformed;

    const size_t minimum =
        ptpMinimumMessageLength(static_cast<PTPMessageType>(data[0] & 0x0F));
    if ((data[1] & 0x0F) != kPTPVersion || minimum == 0) return PTPMessageCheck::NotOurs;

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

bool ptpParseHeader(const uint8_t* data, size_t len, PTPHeader& header) {
    if (data == nullptr || len < kPTPHeaderSize) return false;

    header.transportAndType = data[0];
    // Whole, like the octet before it: the high nibble is the minor version,
    // which the Linux daemon reports.
    header.versionPTP = data[1];

    if ((header.versionPTP & 0x0F) != kPTPVersion) return false;

    header.messageLength = (static_cast<uint16_t>(data[2]) << 8) | data[3];
    header.domainNumber = data[4];
    header.reserved1 = data[5];
    header.flagField = (static_cast<uint16_t>(data[6]) << 8) | data[7];

    header.correctionField = ptpReadCorrectionField(data);

    header.reserved2 = 0;
    for (int i = 0; i < 4; ++i) {
        header.reserved2 = (header.reserved2 << 8) | data[16 + i];
    }

    ptpParsePortIdentity(data, 20, header.sourcePortIdentity);

    header.sequenceId = (static_cast<uint16_t>(data[30]) << 8) | data[31];
    header.controlField = data[32];
    header.logMessageInterval = static_cast<int8_t>(data[33]);

    return true;
}

bool ptpParseTimestamp(const uint8_t* data, size_t offset, PTPTimestamp& ts) {
    ts.secondsHi = (static_cast<uint16_t>(data[offset]) << 8) |
                    data[offset + 1];
    ts.secondsLo = (static_cast<uint32_t>(data[offset + 2]) << 24) |
                    (static_cast<uint32_t>(data[offset + 3]) << 16) |
                    (static_cast<uint32_t>(data[offset + 4]) << 8) |
                    data[offset + 5];
    ts.nanoseconds = (static_cast<uint32_t>(data[offset + 6]) << 24) |
                     (static_cast<uint32_t>(data[offset + 7]) << 16) |
                     (static_cast<uint32_t>(data[offset + 8]) << 8) |
                     data[offset + 9];
    // Forty-eight bits of seconds do not fit in 64 bits of nanoseconds, and
    // the arithmetic downstream is signed. Below 2^33 seconds -- the year
    // 2242 -- a timestamp plus any two corrections does.
    return ts.secondsHi < 2;
}

void ptpParseClockIdentity(const uint8_t* data, size_t offset, PTPClockIdentity& id) {
    for (int i = 0; i < 8; ++i) {
        id.id[i] = data[offset + i];
    }
}

void ptpParsePortIdentity(const uint8_t* data, size_t offset, PTPPortIdentity& pid) {
    ptpParseClockIdentity(data, offset, pid.clockIdentity);
    pid.portNumber = (static_cast<uint16_t>(data[offset + 8]) << 8) | data[offset + 9];
}

PTPAnnounceData ptpParseAnnounce(const PTPHeader& header, const uint8_t* data) {
    const auto word = [data](size_t at) {
        return static_cast<uint16_t>((data[at] << 8) | data[at + 1]);
    };
    // originTimestamp at 34 and currentUtcOffset at 44 are not read. The second
    // is for a clock that has to be set to UTC, and no port here sets one: a
    // slave gives the grandmaster's own timescale, which is what
    // a=mediaclk:direct counts in (RFC 7273 sec 5.2).
    PTPAnnounceData announce{};
    announce.setSourcePort(header.sourcePortIdentity);
    announce.dataset.priority1 = data[47];
    announce.dataset.clockClass = data[48];
    announce.dataset.clockAccuracy = data[49];
    announce.dataset.offsetScaledLogVariance = word(50);
    announce.dataset.priority2 = data[52];
    PTPClockIdentity grandmaster{};
    ptpParseClockIdentity(data, 53, grandmaster);
    announce.setGrandmasterId(grandmaster);
    announce.dataset.stepsRemoved = word(61);
    announce.timeSource = data[63];
    announce.logAnnounceInterval = header.logMessageInterval;
    return announce;
}

}  // namespace AES67
