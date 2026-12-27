//
// TestLockFreeJitterBuffer.cpp
// AES67 core
//
// The jitter buffer the receive path reads through, which nothing had ever
// tested: no suite in this tree so much as named it. What covered it was
// whatever RTPReceiver happened to do with real packets on a real socket,
// which is to say nothing that runs in a gate.
//
// It is a slot-per-position circular buffer with an atomic state machine per
// slot -- EMPTY, WRITING, READY, READING -- written by the network thread and
// read by the audio thread. What these cases pin is what comes out: which
// packet a position gives, and whether a slot whose packet was refused can be
// used again.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RTP/LockFreeCircularJitterBuffer.h"

#include <cstdint>
#include <numeric>
#include <optional>
#include <vector>

using namespace AES67;

namespace {

using Bytes = std::vector<uint8_t>;

Bytes payload(size_t length, uint8_t first = 0) {
    Bytes bytes(length);
    std::iota(bytes.begin(), bytes.end(), first);
    return bytes;
}

bool put(LockFreeCircularJitterBuffer& buffer, const Bytes& bytes, uint64_t position,
         uint64_t playing) {
    return buffer.addPacket(bytes.data(), bytes.size(), position, playing);
}

/// The packet at a position, or nothing.
std::optional<Bytes> take(LockFreeCircularJitterBuffer& buffer, uint64_t position,
                          size_t room = 1500) {
    Bytes out(room);
    size_t length = 0;
    if (!buffer.getNextPacket(out.data(), out.size(), length, position)) return std::nullopt;
    out.resize(length);
    return out;
}

} // namespace

TEST_CASE("A depth outside the allowed range is clamped and rounded") {
    // The mask that indexes a slot is bufferSize_ - 1, so the size has to be
    // a power of two for it to be a modulo at all.
    CHECK(LockFreeCircularJitterBuffer(100).getMaxBufferSize() == 128);
    CHECK(LockFreeCircularJitterBuffer(128).getMaxBufferSize() == 128);

    CHECK(LockFreeCircularJitterBuffer(1).getMaxBufferSize() ==
          LockFreeCircularJitterBuffer::MIN_BUFFER_SIZE);
    CHECK(LockFreeCircularJitterBuffer(1u << 20).getMaxBufferSize() ==
          LockFreeCircularJitterBuffer::MAX_BUFFER_SIZE);
}

TEST_CASE("A packet put in comes back out once") {
    LockFreeCircularJitterBuffer buffer(64);
    const Bytes sent = payload(240, 7);
    REQUIRE(put(buffer, sent, 42, /*playing=*/42));

    CHECK(take(buffer, 42) == sent);
    CHECK_FALSE(take(buffer, 42).has_value());
}

TEST_CASE("Asking for a position nothing wrote answers no") {
    LockFreeCircularJitterBuffer buffer(64);
    CHECK_FALSE(take(buffer, 1).has_value());
}

TEST_CASE("A slot holding an older packet is released") {
    // Positions a whole buffer apart share a slot. Asking for one and finding
    // the other is the wrap-around case, and the slot has to come back to
    // EMPTY: held, it would refuse every packet that lands in it.
    LockFreeCircularJitterBuffer buffer(64);
    const Bytes fresh = payload(120, 9);
    REQUIRE(put(buffer, payload(100), 5, /*playing=*/5));
    CHECK_FALSE(put(buffer, fresh, 5 + 64, /*playing=*/5));

    CHECK_FALSE(take(buffer, 5 + 64).has_value());
    CHECK(put(buffer, fresh, 5 + 64, /*playing=*/5));
    CHECK(take(buffer, 5 + 64) == fresh);
}

TEST_CASE("A slot holding a packet whose turn is still to come is left alone") {
    // The other side of the same wrap: the writer is a buffer ahead, and the
    // older packet asked for is the one that never came.
    LockFreeCircularJitterBuffer buffer(64);
    const Bytes sent = payload(100);
    REQUIRE(put(buffer, sent, 5 + 64, /*playing=*/5));

    CHECK_FALSE(take(buffer, 5).has_value());
    CHECK(take(buffer, 5 + 64) == sent);
}

TEST_CASE("A packet whose turn has passed gives up its slot, and no other does") {
    LockFreeCircularJitterBuffer buffer(64);
    const Bytes fresh = payload(120, 9);
    REQUIRE(put(buffer, payload(100, 1), 5, /*playing=*/5));

    // Still to be played: position 5 is what the reader wants next.
    CHECK_FALSE(put(buffer, fresh, 5 + 64, /*playing=*/5));
    // Passed: the reader is at 6.
    REQUIRE(put(buffer, fresh, 5 + 64, /*playing=*/6));

    CHECK(take(buffer, 5 + 64) == fresh);
    CHECK_FALSE(take(buffer, 5 + 64).has_value());
}

TEST_CASE("A packet that does not fit the caller's buffer is released too") {
    // Same bookkeeping, a different reason to refuse: the packet is the one
    // asked for and there is nowhere to put it.
    LockFreeCircularJitterBuffer buffer(64);
    const Bytes sent = payload(300);
    REQUIRE(put(buffer, sent, 9, /*playing=*/9));

    CHECK_FALSE(take(buffer, 9, /*room=*/64).has_value());
    CHECK_FALSE(take(buffer, 9).has_value());
    CHECK(put(buffer, sent, 9, /*playing=*/9));
    CHECK(take(buffer, 9) == sent);
}

TEST_CASE("The buffer keeps no idea of where the stream is up to") {
    // There were two readers, identical but for a line advancing a member
    // nothing read. What is left says only what the caller asks it: two reads
    // of the same position, one after the other, are a read and then a miss,
    // and reading 11 does not make 12 appear.
    LockFreeCircularJitterBuffer buffer(64);
    const Bytes sent = payload(80);
    REQUIRE(put(buffer, sent, 11, /*playing=*/11));
    REQUIRE(put(buffer, sent, 13, /*playing=*/11));

    CHECK(take(buffer, 11).has_value());
    CHECK_FALSE(take(buffer, 11).has_value());

    // 12 never arrived, and nothing here pretends otherwise; 13 did, and is
    // still there to be asked for.
    CHECK_FALSE(take(buffer, 12).has_value());
    CHECK(take(buffer, 13).has_value());
}

TEST_CASE("Reset empties every slot") {
    LockFreeCircularJitterBuffer buffer(64);
    const Bytes sent = payload(50);
    for (uint64_t position = 0; position < 64; ++position) {
        REQUIRE(put(buffer, sent, position, /*playing=*/0));
    }
    CHECK_FALSE(put(buffer, sent, 64, /*playing=*/0));

    buffer.reset();
    for (uint64_t position = 0; position < 64; ++position) {
        CHECK_FALSE(take(buffer, position).has_value());
        CHECK(put(buffer, sent, position + 64, /*playing=*/0));
    }
}
