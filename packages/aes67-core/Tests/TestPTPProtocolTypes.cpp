//
// TestPTPProtocolTypes.cpp
// AES67 core
// What every receiver has to check in a PTP message, and the correctionField.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPProtocolTypes.h"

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
        message[3] = each.length;

        CHECK(ptpMessageIsWellFormed(message, each.length));
        CHECK(ptpMessageIsWellFormed(message, sizeof(message)));  // padded
        CHECK_FALSE(ptpMessageIsWellFormed(message, each.length - 1U));

        message[3] = static_cast<uint8_t>(each.length - 1);
        CHECK_FALSE(ptpMessageIsWellFormed(message, sizeof(message)));
        message[3] = each.length;

        // sec 5.3.3: 999999999 is the last nanosecond there is.
        message[40] = 0x3B; message[41] = 0x9A; message[42] = 0xC9; message[43] = 0xFF;
        CHECK(ptpMessageIsWellFormed(message, each.length));
        message[42] = 0xCA; message[43] = 0x00;
        CHECK_FALSE(ptpMessageIsWellFormed(message, each.length));
    }
}

TEST_CASE("A message of a type nobody reads is not a malformed one") {
    uint8_t message[64];
    std::memset(message, 0, sizeof(message));
    message[3] = 44;
    CHECK_FALSE(ptpMessageIsMalformed(message, 44));
    CHECK(ptpMessageIsMalformed(message, 43));
    CHECK(ptpMessageIsMalformed(message, 1));
    CHECK(ptpMessageIsMalformed(message, 0));

    for (const PTPMessageType type : {PTPMessageType::Signaling, PTPMessageType::Management}) {
        message[0] = static_cast<uint8_t>(type);
        CHECK_FALSE(ptpMessageIsWellFormed(message, 44));
        CHECK_FALSE(ptpMessageIsMalformed(message, 44));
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
