//
// TestPTPProtocolTypes.cpp
// AES67 core
// What every receiver has to check in a PTP message, and the correctionField.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPProtocolTypes.h"

#include <array>
#include <cstdint>
#include <cstring>

using namespace AES67;

TEST_CASE("A length or a timestamp the standard does not allow is refused") {
    // Every type this repository reads, by its size in sec 13.
    const struct {
        PTPMessageType type;
        uint8_t length;
    } types[] = {{PTPMessageType::Sync, 44},        {PTPMessageType::Delay_Req, 44},
                 {PTPMessageType::Follow_Up, 44},   {PTPMessageType::Delay_Resp, 54},
                 {PTPMessageType::Pdelay_Req, 54},  {PTPMessageType::Pdelay_Resp, 54},
                 {PTPMessageType::Pdelay_Resp_FU, 54}, {PTPMessageType::Announce, 64}};

    for (const auto& each : types) {
        CAPTURE(static_cast<int>(each.type));
        uint8_t message[80];
        std::memset(message, 0, sizeof(message));
        message[0] = static_cast<uint8_t>(each.type);
        message[1] = 2;
        message[3] = each.length;

        CHECK(ptpCheckMessage(message, each.length) == PTPMessageCheck::Ok);
        CHECK(ptpCheckMessage(message, sizeof(message)) == PTPMessageCheck::Ok);  // padded
        CHECK(ptpCheckMessage(message, each.length - 1U) == PTPMessageCheck::Malformed);
        CHECK(ptpCheckMessage(message, 4) == PTPMessageCheck::Malformed);

        message[3] = static_cast<uint8_t>(each.length - 1);
        CHECK(ptpCheckMessage(message, sizeof(message)) == PTPMessageCheck::Malformed);
        message[3] = each.length;

        // sec 5.3.3: 999999999 is the last nanosecond there is.
        message[40] = 0x3B; message[41] = 0x9A; message[42] = 0xC9; message[43] = 0xFF;
        CHECK(ptpCheckMessage(message, each.length) == PTPMessageCheck::Ok);
        message[42] = 0xCA; message[43] = 0x00;
        CHECK(ptpCheckMessage(message, each.length) == PTPMessageCheck::Malformed);
    }
}

TEST_CASE("Another version or a type nobody reads is not a malformed message") {
    uint8_t message[64];
    std::memset(message, 0, sizeof(message));
    message[1] = 0x12;  // 2.1: the high nibble is the minor version
    message[3] = 44;
    CHECK(ptpCheckMessage(message, 44) == PTPMessageCheck::Ok);

    for (const PTPMessageType type : {PTPMessageType::Signaling, PTPMessageType::Management}) {
        message[0] = static_cast<uint8_t>(type);
        CHECK(ptpCheckMessage(message, 44) == PTPMessageCheck::NotOurs);
    }

    // IEEE 1588-2002: versionPTP 1, versionNetwork 1.
    const uint8_t version1[64] = {0x00, 0x01, 0x00, 0x01};
    CHECK(ptpCheckMessage(version1, sizeof(version1)) == PTPMessageCheck::NotOurs);

    CHECK(ptpCheckMessage(message, 3) == PTPMessageCheck::Malformed);
    CHECK(ptpCheckMessage(nullptr, 44) == PTPMessageCheck::Malformed);
}

TEST_CASE("Every field of the header is read from its octets") {
    // sec 13.3.1, Table 18. Octet n holds 0x80 + n, but the first two: a
    // Delay_Req of majorSdoId 1, and version 2.1.
    uint8_t message[kPtpHeaderSize];
    for (size_t i = 0; i < sizeof(message); ++i) message[i] = static_cast<uint8_t>(0x80 + i);
    message[0] = 0x11;
    message[1] = 0x12;

    const PTPHeader header = ptpReadHeader(message);
    CHECK(header.getMessageType() == PTPMessageType::Delay_Req);
    CHECK(header.getMajorSdoId() == 1);
    CHECK(header.versionPTP == 2);
    CHECK(header.messageLength == 0x8283);
    CHECK(header.domainNumber == 0x84);
    CHECK(header.reserved1 == 0x85);
    CHECK(header.flagField == 0x8687);
    CHECK(static_cast<uint64_t>(header.correctionField) == 0x88898A8B8C8D8E8FULL);
    CHECK(header.reserved2 == 0x90919293U);
    const std::array<uint8_t, 8> clock{0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0x9B};
    CHECK(header.sourcePortIdentity.clockIdentity.id == clock);
    CHECK(header.sourcePortIdentity.portNumber == 0x9C9D);
    CHECK(header.sequenceId == 0x9E9F);
    CHECK(header.controlField == 0xA0);
    CHECK(header.logMessageInterval == -95);  // 0xA1
}

TEST_CASE("A master hears its own profile, and a Delay_Req of version 1 hardware") {
    for (const PTPMessageType type :
         {PTPMessageType::Sync, PTPMessageType::Delay_Req, PTPMessageType::Announce}) {
        CAPTURE(static_cast<int>(type));
        CHECK(ptpIsForMasterOf(0, type, 0));
        CHECK(ptpIsForMasterOf(1, type, 1));
        CHECK_FALSE(ptpIsForMasterOf(1, type, 0));
        CHECK_FALSE(ptpIsForMasterOf(0, type, 2));
        CHECK_FALSE(ptpIsForMasterOf(0, type, 3));
        CHECK(ptpIsForMasterOf(0, type, 1) == (type == PTPMessageType::Delay_Req));
    }
}

TEST_CASE("Corrections add up without overflowing and keep their sign") {
    CHECK(ptpCorrectionToNanoseconds(65536) == 1);
    CHECK(ptpCorrectionToNanoseconds(-65536) == -1);
    CHECK(ptpCorrectionToNanoseconds(32768, 32768) == 1);    // two halves
    CHECK(ptpCorrectionToNanoseconds(-32768, -32768) == -1);
    CHECK(ptpCorrectionToNanoseconds(INT64_MAX, INT64_MAX) == (INT64_C(1) << 48) - 1);
    CHECK(ptpCorrectionToNanoseconds(INT64_MIN, INT64_MIN) == -(INT64_C(1) << 48));
}

TEST_CASE("An Announce's source port reads back as it was set") {
    PTPPortIdentity port;
    port.clockIdentity.id = {1, 2, 3, 4, 5, 6, 7, 8};
    port.portNumber = 0x1234;
    PTPAnnounceData announce{};
    announce.setSourcePort(port);
    CHECK(announce.sourcePort() == port);
    port.portNumber = 0x3412;
    CHECK_FALSE(announce.sourcePort() == port);
}
