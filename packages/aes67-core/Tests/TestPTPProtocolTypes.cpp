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
#include <set>
#include <string>

using namespace AES67;

TEST_CASE("An address every host has is not one to build an identity from") {
    const uint8_t zero[6] = {};
    const uint8_t placeholder[6] = {0x02, 0, 0, 0, 0, 0};
    CHECK_FALSE(isOwnMAC(zero));
    CHECK_FALSE(isOwnMAC(placeholder));

    // One bit away from each: a real one, assigned or local.
    const uint8_t assigned[6] = {0x00, 0, 0, 0, 0, 0x01};
    const uint8_t local[6] = {0x02, 0, 0, 0, 0, 0x01};
    const uint8_t otherLocal[6] = {0x06, 0, 0, 0, 0, 0};
    CHECK(isOwnMAC(assigned));
    CHECK(isOwnMAC(local));
    CHECK(isOwnMAC(otherLocal));
}

TEST_CASE("An identity made from a host's own number is local, kept and its own") {
    std::array<uint8_t, 16> host{};
    // Every single bit of the number gives another identity, and none of them
    // could be an address some maker assigned: in an EUI-64 bit 1 of the
    // first octet says local, and bit 0 a group.
    std::set<std::string> seen;
    for (size_t bit = 0; bit < 128; ++bit) {
        CAPTURE(bit);
        host.fill(0);
        host[bit / 8] = static_cast<uint8_t>(1U << (bit % 8));
        const PTPClockIdentity identity = PTPClockIdentity::fromHostId(host);
        CHECK((identity.id[0] & 0x03) == 0x02);
        CHECK(identity == PTPClockIdentity::fromHostId(host));
        CHECK(seen.insert(identity.toString()).second);
    }
}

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
