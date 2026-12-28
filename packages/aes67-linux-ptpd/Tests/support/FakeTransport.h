//
// FakeTransport.h
// aes67-linux-ptpd - Tests
//
// The network and the clock of a Grandmaster, without either. The transport
// stamps as the PHY of a Compute Module 5 does, limits included: the time a
// Sync left comes back late, and a message of PTP 2.1 is not stamped.
//
#pragma once

#include "PtpTransport.h"
#include "PtpWire.h"

#include "NetworkEngine/PTP/PTPClockSource.h"

#include <chrono>
#include <cstring>
#include <deque>
#include <vector>

namespace AES67::LinuxPtpd::Tests {

/// A clock that ticks with the test, and counts how often it is read.
struct FakeClock : PTPClockSource {
    uint64_t nowNs = 1000ULL * 1000000000ULL;
    mutable int reads = 0;

    uint64_t currentTimeNs() const override {
        ++reads;
        return nowNs;
    }
    uint8_t clockClass() const override { return 248; }
    PTPClockAccuracy clockAccuracy() const override { return PTPClockAccuracy::Unknown; }
    std::string name() const override { return "fake"; }
};

struct FakeTransport : PtpTransport {
    struct Sent {
        std::vector<uint8_t> bytes;
        PTPHeader header;
        int64_t atMs;
        bool is(PTPMessageType type) const { return header.getMessageType() == type; }
    };

    FakeClock& clock;
    int64_t nowMs = 0;
    std::vector<Sent> sent;

    std::array<uint8_t, 6> address{0xB8, 0x27, 0xEB, 0x01, 0x02, 0x03};
    bool hardware = true;
    int64_t stampDelayMs = 3;
    bool stamps = true;
    int64_t stampOffsetNs = 0;  ///< of another clock, when not zero
    bool link = true;
    bool stampingWorks = true;
    int stampingRestarts = 0;

    explicit FakeTransport(FakeClock& clockIn) : clock(clockIn) {}

    size_t count(PTPMessageType type) const {
        size_t n = 0;
        for (const Sent& s : sent) n += s.is(type) ? 1 : 0;
        return n;
    }

    const Sent* last(PTPMessageType type) const {
        for (auto it = sent.rbegin(); it != sent.rend(); ++it) {
            if (it->is(type)) return &*it;
        }
        return nullptr;
    }

    /// Puts a message on the wire to us, stamped as the hardware would.
    void deliver(Channel channel, std::vector<uint8_t> bytes) {
        const bool stamped = channel == Channel::Event && (!hardware || (bytes[1] >> 4) == 0);
        arriving_.push_back({channel, std::move(bytes), stamped ? clock.nowNs : 0});
    }

    // PtpTransport.
    const std::array<uint8_t, 6>& mac() const override { return address; }
    bool hardwareTimestamps() const override { return hardware; }
    bool linkUp() const override { return link; }

    bool restartStamping(std::string& error) override {
        ++stampingRestarts;
        if (!stampingWorks) error = "stamping refused";
        return stampingWorks;
    }

    bool sendEvent(const uint8_t* data, size_t length, std::string& error) override {
        if (!record(data, length, error)) return false;
        if (stamps) {
            departed_.push_back({nowMs + stampDelayMs, sent.back().header.sequenceId,
                                 clock.nowNs + static_cast<uint64_t>(stampOffsetNs)});
        }
        return true;
    }

    bool sendGeneral(const uint8_t* data, size_t length, std::string& error) override {
        return record(data, length, error);
    }

    bool transmitTimestamp(uint16_t& sequenceId, uint64_t& transmitTimeNs) override {
        if (departed_.empty() || departed_.front().readyAtMs > nowMs) return false;
        sequenceId = departed_.front().sequenceId;
        transmitTimeNs = departed_.front().timeNs;
        departed_.pop_front();
        return true;
    }

    bool receive(Channel channel, uint8_t* buffer, size_t capacity, size_t& length,
                 uint64_t& receiveTimeNs) override {
        for (auto it = arriving_.begin(); it != arriving_.end(); ++it) {
            if (it->channel != channel) continue;
            length = std::min(capacity, it->bytes.size());
            std::memcpy(buffer, it->bytes.data(), length);
            receiveTimeNs = it->timeNs;
            arriving_.erase(it);
            return true;
        }
        return false;
    }

private:
    struct Departed {
        int64_t readyAtMs;
        uint16_t sequenceId;
        uint64_t timeNs;
    };
    struct Arriving {
        Channel channel;
        std::vector<uint8_t> bytes;
        uint64_t timeNs;
    };

    bool record(const uint8_t* data, size_t length, std::string&) {
        Sent message{{data, data + length}, {}, nowMs};
        parseHeader(data, length, message.header);
        sent.push_back(message);
        return true;
    }

    std::deque<Departed> departed_;
    std::deque<Arriving> arriving_;
};

inline uint16_t read16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

/// The Timestamp at octet 34, which every message read here has there.
inline uint64_t timestampOf(const std::vector<uint8_t>& message) {
    uint64_t seconds = 0;
    for (size_t i = 34; i < 40; ++i) seconds = (seconds << 8) | message[i];
    uint64_t nanoseconds = 0;
    for (size_t i = 40; i < 44; ++i) nanoseconds = (nanoseconds << 8) | message[i];
    return seconds * 1000000000ULL + nanoseconds;
}

}  // namespace AES67::LinuxPtpd::Tests
