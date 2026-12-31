//
// TestPTPProtocolTypes.cpp
// AES67 core
// What every receiver has to check in a PTP message, the correctionField, and
// the decoding of the header, the Timestamp and the identities.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPProtocolTypes.h"
#include "NetworkEngine/PTP/RefclkIdentity.h"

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

TEST_CASE("Every field of an Announce is read from its own octets") {
    std::array<uint8_t, 64> message{};
    for (size_t i = 34; i < message.size(); ++i) message[i] = static_cast<uint8_t>(i);
    PTPHeader header{};
    header.sourcePortIdentity.clockIdentity.id = {1, 2, 3, 4, 5, 6, 7, 8};
    header.sourcePortIdentity.portNumber = 0x0901;
    header.logMessageInterval = -2;

    const PTPAnnounceData read = ptpParseAnnounce(header, message.data());
    CHECK(read.dataset.priority1 == 47);
    CHECK(read.dataset.clockClass == 48);
    CHECK(read.dataset.clockAccuracy == 49);
    CHECK(read.dataset.offsetScaledLogVariance == 0x3233);
    CHECK(read.dataset.priority2 == 52);
    CHECK(read.grandmasterId().id == std::array<uint8_t, 8>{53, 54, 55, 56, 57, 58, 59, 60});
    CHECK(read.dataset.stepsRemoved == 0x3D3E);
    CHECK(read.timeSource == 63);
    CHECK(read.logAnnounceInterval == -2);
    CHECK(read.sourcePort() == header.sourcePortIdentity);
}

TEST_CASE("Corrections add up without overflowing and keep their sign") {
    CHECK(ptpCorrectionToNanoseconds(65536) == 1);
    CHECK(ptpCorrectionToNanoseconds(-65536) == -1);
    CHECK(ptpCorrectionToNanoseconds(32768, 32768) == 1);    // two halves
    CHECK(ptpCorrectionToNanoseconds(-32768, -32768) == -1);
    CHECK(ptpCorrectionToNanoseconds(INT64_MAX, INT64_MAX) == (INT64_C(1) << 48) - 1);
    CHECK(ptpCorrectionToNanoseconds(INT64_MIN, INT64_MIN) == -(INT64_C(1) << 48));
}

TEST_CASE("Every field of the common header is read from its own octets") {
    // Sec 13.3.1, Table 18, no two octets alike where a swap could hide.
    const uint8_t message[34] = {
        0x1B,                                            // majorSdoId 1, Announce
        0x12,                                            // minor version 1, versionPTP 2
        0x01, 0x40,                                      // messageLength 320
        0x7F,                                            // domainNumber 127
        0xA5,                                            // reserved
        0x02, 0x04,                                      // flagField
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFD, 0x80, 0x00,  // correction -2.5 ns
        0xDE, 0xAD, 0xBE, 0xEF,                          // reserved
        0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88,  // clockIdentity
        0x9A, 0xBC,                                      // portNumber
        0xC1, 0xD2,                                      // sequenceId
        0x05,                                            // controlField
        0xFD};                                           // logMessageInterval -3

    PTPHeader header{};
    REQUIRE(ptpParseHeader(message, sizeof(message), header));
    CHECK(header.getMajorSdoId() == 1);
    CHECK(header.getMessageType() == PTPMessageType::Announce);
    CHECK(header.versionPTP == 0x12);  // both nibbles: the minor one is reported
    CHECK(header.messageLength == 320);
    CHECK(header.domainNumber == 127);
    CHECK(header.reserved1 == 0xA5);
    CHECK(header.flagField == 0x0204);
    CHECK(header.correctionField == -163840);  // -2.5 times 2^16
    CHECK(header.reserved2 == 0xDEADBEEFU);
    const std::array<uint8_t, 8> clock = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
    CHECK(header.sourcePortIdentity.clockIdentity.id == clock);
    CHECK(header.sourcePortIdentity.portNumber == 0x9ABC);
    CHECK(header.sequenceId == 0xC1D2);
    CHECK(header.controlField == 5);
    CHECK(header.logMessageInterval == -3);
}

TEST_CASE("A short header or another version is not decoded") {
    uint8_t message[34] = {};
    message[1] = 2;
    PTPHeader header{};
    CHECK(ptpParseHeader(message, 34, header));
    CHECK_FALSE(ptpParseHeader(message, 33, header));
    CHECK_FALSE(ptpParseHeader(message, 0, header));
    for (const uint8_t version : {0, 1, 3}) {
        CAPTURE(static_cast<int>(version));
        message[1] = version;
        CHECK_FALSE(ptpParseHeader(message, 34, header));
    }
}

TEST_CASE("No datagram is no header") {
    PTPHeader header{};
    CHECK_FALSE(ptpParseHeader(nullptr, 34, header));
}

TEST_CASE("A Timestamp is 48 bits of seconds and 32 of nanoseconds, at its offset") {
    // Sec 5.3.3. Two octets before it, which must not be read.
    uint8_t message[12] = {0xEE, 0xEE, 0x00, 0x01, 0x12, 0x34,
                           0x56, 0x78, 0x3B, 0x9A, 0xC9, 0xFF};
    PTPTimestamp timestamp;
    REQUIRE(ptpParseTimestamp(message, 2, timestamp));
    CHECK(timestamp.secondsHi == 1);
    CHECK(timestamp.secondsLo == 0x12345678U);
    CHECK(timestamp.nanoseconds == 999999999U);

    // 2^33 seconds is the first that does not fit downstream.
    message[3] = 2;
    CHECK_FALSE(ptpParseTimestamp(message, 2, timestamp));
    message[2] = 1;
    message[3] = 0;
    CHECK_FALSE(ptpParseTimestamp(message, 2, timestamp));
}

TEST_CASE("A PortIdentity is eight octets of clock and two of port, at its offset") {
    // Sec 5.3.5, and sec 5.3.4 for the clock.
    const uint8_t message[13] = {0xEE, 0xEE, 0xEE, 0x01, 0x02, 0x03, 0x04,
                                 0x05, 0x06, 0x07, 0x08, 0x12, 0x34};
    const std::array<uint8_t, 8> clock = {1, 2, 3, 4, 5, 6, 7, 8};

    PTPClockIdentity identity;
    ptpParseClockIdentity(message, 3, identity);
    CHECK(identity.id == clock);

    PTPPortIdentity port;
    ptpParsePortIdentity(message, 3, port);
    CHECK(port.clockIdentity.id == clock);
    CHECK(port.portNumber == 0x1234);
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

TEST_CASE("An Identity Is Written The Way A Session Description Has It") {
    CHECK(AES67::asRefclkIdentity("00:1d:c1:ff:fe:12:34:56") == "00-1D-C1-FF-FE-12-34-56");
    CHECK(AES67::asRefclkIdentity("00-1D-C1-FF-FE-12-34-56") == "00-1D-C1-FF-FE-12-34-56");
    CHECK(AES67::asRefclkIdentity("").empty());
}
