//
// TestStreamConformance.cpp
// AES67 macOS Driver
//
// What a stream has to survive that the audio path suite, which sends one
// sender's packets in order, never does: a sender that restarts, a second one
// on the same port, a source the description does not name, a packet that is
// lost, a packet time that is not a whole number of samples when written down.
//
// Each packet carries its own number as its sample value, so what came out of
// the ring buffers reads back as a list of packets and is compared whole --
// order, holes and lengths -- rather than sampled. The list does not depend on
// when anything ran, only the few cases about time do.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/SDPParser.h"
#include "NetworkEngine/RTP/RTPReceiver.h"
#include "NetworkEngine/RTP/RTPTransmitter.h"
#include "NetworkEngine/RTP/SimpleRTP.h"
#include "NetworkEngine/StreamChannelMapper.h"
#include "Shared/RingBuffer.hpp"
#include "Tests/support/RingBuffers.h"

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace AES67;
using Clock = std::chrono::steady_clock;
using std::chrono::microseconds;
using std::chrono::milliseconds;

namespace {

constexpr uint32_t kSender = 0x11111111;
constexpr uint32_t kOtherSender = 0x22222222;

constexpr size_t kRingCapacity = 16384;

/// Stereo L16 to the loopback, plus whatever lines the case is about.
SDPSession stereo(uint16_t port, const std::string& ptime = "1", const std::string& extra = "") {
    const auto parsed = SDPParser::parseString(
        "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=Conformance\r\nc=IN IP4 127.0.0.1\r\nt=0 0\r\n"
        "m=audio " + std::to_string(port) + " RTP/AVP 96\r\na=rtpmap:96 L16/48000/2\r\n"
        "a=ptime:" + ptime + "\r\n" + extra);
    REQUIRE(parsed);
    return *parsed;
}

/// One UDP socket sending packets made to order. Channel 0 carries the
/// packet's number and channel 1 the same number negated.
class Wire {
public:
    explicit Wire(uint16_t port, int frames = 48) : frames_(frames) {
        fd_ = socket(AF_INET, SOCK_DGRAM, 0);
        to_.sin_family = AF_INET;
        to_.sin_addr.s_addr = inet_addr("127.0.0.1");
        to_.sin_port = htons(port);
    }
    ~Wire() { ::close(fd_); }
    Wire(const Wire&) = delete;
    Wire& operator=(const Wire&) = delete;

    /// The RTP timestamp of sequence number 0.
    uint32_t epoch{0};

    void send(uint32_t ssrc, uint16_t sequence, int number) const {
        RTP::RTPHeader header{};
        header.version = 2;
        header.payloadType = 96;
        header.sequenceNumber = sequence;
        header.timestamp = epoch + static_cast<uint32_t>(sequence) * static_cast<uint32_t>(frames_);
        header.ssrc = ssrc;
        header.toNetworkOrder();

        std::vector<uint8_t> bytes(sizeof(header));
        std::memcpy(bytes.data(), &header, sizeof(header));
        for (int frame = 0; frame < frames_; ++frame) {
            for (const int value : {number, -number}) {
                bytes.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
                bytes.push_back(static_cast<uint8_t>(value & 0xFF));
            }
        }
        CHECK(sendto(fd_, bytes.data(), bytes.size(), 0,
                     reinterpret_cast<const sockaddr*>(&to_), sizeof(to_)) > 0);
    }

    /// `count` packets at the packet rate, sequence and number going up.
    void run(uint32_t ssrc, uint16_t sequence, int number, int count) const {
        auto at = Clock::now();
        for (int i = 0; i < count; ++i) {
            std::this_thread::sleep_until(at);
            send(ssrc, static_cast<uint16_t>(sequence + i), number + i);
            at += microseconds(frames_ * 1000 / 48);
        }
    }

private:
    int fd_{-1};
    int frames_;
    sockaddr_in to_{};
};

/// A receiver with somebody reading what it writes, as the device does.
class Listener {
public:
    explicit Listener(const SDPSession& sdp, uint32_t playoutDelaySamples = 0,
                      std::vector<ChannelRoute> routes = {}, std::vector<size_t> channels = {0, 1})
        : rings_(makeRings(kRingCapacity))
        , channels_(std::move(channels))
        , heard_(channels_.size()) {
        ChannelMapping mapping;
        mapping.streamID = StreamID::generate();
        mapping.streamName = sdp.sessionName;
        mapping.streamChannelCount = sdp.numChannels;
        mapping.deviceChannelCount = sdp.numChannels;
        mapping.routes = std::move(routes);
        receiver_ = std::make_unique<RTPReceiver>(sdp, mapping, rings_, 0, "", playoutDelaySamples);
        REQUIRE(receiver_->start());
        reader_ = std::thread([this] {
            while (reading_) {
                drain();
                std::this_thread::sleep_for(milliseconds(1));
            }
        });
        std::this_thread::sleep_for(milliseconds(30));
    }
    ~Listener() { finish(); }
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    /// Lets the last packets through, stops everything and collects.
    void finish() {
        if (!reader_.joinable()) return;
        std::this_thread::sleep_for(milliseconds(60));
        receiver_->stop();
        reading_ = false;
        reader_.join();
        drain();
    }

    /// The packets heard on the index-th listened channel, 0 for a silent one.
    /// A packet that is not whole or not alike throughout is -9999.
    std::vector<int> packets(size_t index = 0, size_t frames = 48) {
        finish();
        const std::vector<int>& samples = heard_[index];
        std::vector<int> list;
        for (size_t at = 0; at < samples.size(); at += frames) {
            bool whole = at + frames <= samples.size();
            for (size_t i = at; whole && i < at + frames; ++i) whole = samples[i] == samples[at];
            list.push_back(whole ? samples[at] : -9999);
        }
        return list;
    }

    StatisticsSnapshot statistics() const { return receiver_->getStatistics(); }
    void resetStatistics() { receiver_->resetStatistics(); }

    /// When channel 0 first carried a number from `number` on.
    Clock::time_point firstHeard(int number) {
        finish();
        for (const auto& [value, when] : firsts_) {
            if (value >= number) return when;
        }
        return Clock::time_point::max();
    }

private:
    void drain() {
        std::array<float, 1024> block{};
        for (size_t i = 0; i < channels_.size(); ++i) {
            size_t got = 0;
            while ((got = rings_[channels_[i]].read(block.data(), block.size())) > 0) {
                for (size_t s = 0; s < got; ++s) {
                    const int value = static_cast<int>(std::lround(block[s] * 32768.0f));
                    if (i == 0 && (firsts_.empty() || firsts_.back().first != value)) {
                        firsts_.emplace_back(value, Clock::now());
                    }
                    heard_[i].push_back(value);
                }
            }
        }
    }

    DeviceRings rings_;
    std::vector<size_t> channels_;
    std::vector<std::vector<int>> heard_;
    std::vector<std::pair<int, Clock::time_point>> firsts_;
    std::unique_ptr<RTPReceiver> receiver_;
    std::atomic<bool> reading_{true};
    std::thread reader_;
};

/// "1..100 0x3 104..150": the list as runs, which is what a failure has to
/// show.
std::string describe(const std::vector<int>& packets) {
    std::string out;
    for (size_t i = 0; i < packets.size();) {
        size_t end = i + 1;
        const int step = packets[i] == 0 ? 0 : (packets[i] > 0 ? 1 : -1);
        while (end < packets.size() && packets[end] == packets[end - 1] + step) ++end;
        if (!out.empty()) out += ' ';
        out += std::to_string(packets[i]);
        if (step == 0) {
            out += "x" + std::to_string(end - i);
        } else if (end - i > 1) {
            out += ".." + std::to_string(packets[end - 1]);
        }
        i = end;
    }
    return out;
}

/// A packet a transmitter sent, and when it was read back.
struct Sent {
    uint16_t sequence;
    uint32_t timestamp;
    size_t payloadSize;
    Clock::time_point at;
};

/// The first `count` packets of a transmitter on this clock.
std::vector<Sent> sentBy(const SDPSession& sdp, RTPTransmitter::ReferenceClock clock, size_t count) {
    RTP::RTPSocket ear;
    REQUIRE(ear.openReceiver("127.0.0.1", sdp.port, nullptr));

    DeviceRings rings = makeRings(kRingCapacity);
    ChannelMapping mapping;
    mapping.streamID = StreamID::generate();
    mapping.streamChannelCount = sdp.numChannels;
    mapping.deviceChannelCount = sdp.numChannels;
    RTPTransmitter transmitter(sdp, mapping, rings, "", 0, -1, std::move(clock));
    REQUIRE(transmitter.start());

    std::vector<Sent> packets;
    const auto deadline = Clock::now() + milliseconds(500 + 2 * count);
    while (packets.size() < count && Clock::now() < deadline) {
        RTP::RTPPacket packet;
        uint8_t buffer[2048];
        if (ear.receive(packet, buffer, sizeof(buffer)) <= 0) {
            std::this_thread::sleep_for(microseconds(100));
            continue;
        }
        packets.push_back({packet.header.sequenceNumber, packet.header.timestamp,
                           packet.payloadSize, Clock::now()});
    }
    transmitter.stop();
    return packets;
}

} // namespace

// ============================================================================
// A sender that starts over (RFC 3550 appendix A.1)
// ============================================================================

TEST_CASE("A sender that restarts on the same SSRC is heard again") {
    Wire wire(15101);
    Listener listener(stereo(15101));

    wire.run(kSender, 1000, 1, 100);
    const auto restarted = Clock::now();
    wire.run(kSender, 5, 201, 100);

    // The first packet after the jump is the one that raises the suspicion,
    // the second confirms it. Nothing else is missing.
    CHECK(describe(listener.packets()) == "1..100 202..300");

    // The cushion is six packets of 1 ms. The rest is for a busy machine.
    CHECK(listener.firstHeard(201) - restarted < milliseconds(50));
}

TEST_CASE("A sender that restarts a little further back is heard again too") {
    // Within the hundred packets RFC 3550 allows for reordering, but far
    // later than the cushion could have used.
    Wire wire(15102);
    Listener listener(stereo(15102));

    wire.run(kSender, 0, 1, 50);
    wire.epoch = 50 * 48;       // the media clock went on while it restarted
    wire.run(kSender, 0, 201, 100);

    CHECK(describe(listener.packets()) == "1..50 202..300");
}

TEST_CASE("A jump of three hundred resynchronises at once, with no silence for it") {
    Wire wire(15103);
    Listener listener(stereo(15103));

    wire.run(kSender, 1000, 1, 100);
    wire.run(kSender, 1400, 201, 100);

    CHECK(describe(listener.packets()) == "1..100 201..300");
}

TEST_CASE("A jump across the wrap resynchronises as well") {
    Wire wire(15104);
    Listener listener(stereo(15104));

    wire.run(kSender, 65500, 1, 100);     // wraps on the way
    wire.run(kSender, 30000, 201, 100);

    CHECK(describe(listener.packets()) == "1..100 202..300");
}

TEST_CASE("A stray packet does not move a stream that goes on") {
    Wire wire(15105);
    Listener listener(stereo(15105));

    wire.run(kSender, 1000, 1, 50);
    wire.send(kSender, 40000, 999);
    wire.run(kSender, 1050, 51, 50);

    CHECK(describe(listener.packets()) == "1..100");
}

TEST_CASE("Resetting the statistics leaves the audio alone") {
    Wire wire(15106);
    Listener listener(stereo(15106));

    wire.run(kSender, 1000, 1, 50);
    std::this_thread::sleep_for(milliseconds(20));      // the last one arrives
    listener.resetStatistics();
    wire.run(kSender, 1050, 51, 50);

    CHECK(describe(listener.packets()) == "1..100");
    CHECK(listener.statistics().packetsReceived == 50);
}

// ============================================================================
// Two senders on one group and port (RFC 3550 sec 8.2)
// ============================================================================

TEST_CASE("A sender that restarts under a new SSRC is heard after the old one is gone") {
    Wire wire(15111);
    Listener listener(stereo(15111));

    wire.run(kSender, 1000, 1, 100);
    std::this_thread::sleep_for(milliseconds(150));
    wire.run(kOtherSender, 77, 201, 100);

    CHECK(describe(listener.packets()) == "1..100 201..300");
}

TEST_CASE("A second sender is not mixed in, and takes over when the first stops") {
    Wire wire(15112);
    Listener listener(stereo(15112));

    std::thread other([] {
        const Wire second(15112);
        std::this_thread::sleep_for(milliseconds(20));
        // Numbered just ahead of the first one, whose places it would take.
        second.run(kOtherSender, 1023, 1001, 400);
    });
    wire.run(kSender, 1000, 1, 200);
    other.join();

    const std::vector<int> heard = listener.packets();
    CHECK(describe(heard).rfind("1..200 ", 0) == 0);
    REQUIRE(heard.size() > 200);

    // The second began 20 ms in, so it had sent some 180 when the first
    // stopped, and 100 ms more went by before it was taken.
    const int first = heard[200];
    CHECK(first > 1260);
    CHECK(first < 1350);
    CHECK(describe({heard.begin() + 200, heard.end()}) == std::to_string(first) + "..1400");
}

// ============================================================================
// a=source-filter (RFC 4570)
// ============================================================================

TEST_CASE("The source filter decides whose packets are taken") {
    std::string filter;
    std::string expected = "1..20";
    uint16_t port = 0;

    SUBCASE("none: anybody's") { port = 15121; }
    SUBCASE("incl, and the sender is in it") {
        port = 15122;
        filter = "a=source-filter: incl IN IP4 127.0.0.1 127.0.0.1\r\n";
    }
    SUBCASE("incl, and the sender is the last of several") {
        port = 15123;
        filter = "a=source-filter: incl IN IP4 127.0.0.1 192.0.2.1 192.0.2.2 127.0.0.1\r\n";
    }
    SUBCASE("incl, and the sender is not in it") {
        port = 15124;
        filter = "a=source-filter: incl IN IP4 127.0.0.1 192.0.2.1\r\n";
        expected = "";
    }
    SUBCASE("excl, and the sender is in it") {
        port = 15125;
        filter = "a=source-filter: excl IN IP4 * 127.0.0.1\r\n";
        expected = "";
    }
    SUBCASE("excl, and the sender is not in it") {
        port = 15126;
        filter = "a=source-filter: excl IN IP4 * 192.0.2.1\r\n";
    }
    SUBCASE("incl for another destination") {
        port = 15127;
        filter = "a=source-filter: incl IN IP4 239.1.1.1 192.0.2.1\r\n";
    }

    Wire wire(port);
    Listener listener(stereo(port, "1", filter));
    wire.run(kSender, 0, 1, 20);
    CHECK(describe(listener.packets()) == expected);
}

TEST_CASE("A source address that came from no filter line filters nothing") {
    // A session this host built, a saved stream from before filters were kept:
    // the address is there and the sender may well be another.
    SDPSession sdp = stereo(15128);
    sdp.sourceAddress = "192.0.2.1";

    Wire wire(15128);
    Listener listener(sdp);
    wire.run(kSender, 0, 1, 20);
    CHECK(describe(listener.packets()) == "1..20");
}

// ============================================================================
// Lost packets
// ============================================================================

TEST_CASE("A lost packet leaves its own length of silence on every mapped channel") {
    // The first stream channel goes to two device channels, the second to one.
    Wire wire(15131);
    Listener listener(stereo(15131), 0, {{0, 3}, {0, 7}, {1, 9}}, {3, 7, 9});

    wire.run(kSender, 1000, 1, 50);
    wire.run(kSender, 1051, 52, 20);      // one lost
    wire.run(kSender, 1074, 75, 26);      // three lost

    CHECK(describe(listener.packets(0)) == "1..50 0x1 52..71 0x3 75..100");
    CHECK(describe(listener.packets(1)) == "1..50 0x1 52..71 0x3 75..100");
    CHECK(describe(listener.packets(2)) == "-1..-50 0x1 -52..-71 0x3 -75..-100");
    CHECK(listener.statistics().packetsLost == 4);
}

TEST_CASE("A packet that only came late is played and leaves none") {
    Wire wire(15132);
    Listener listener(stereo(15132));

    wire.run(kSender, 1000, 1, 50);
    wire.send(kSender, 1052, 53);
    wire.send(kSender, 1050, 51);
    wire.send(kSender, 1051, 52);
    wire.run(kSender, 1053, 54, 47);

    CHECK(describe(listener.packets()) == "1..100");
}

TEST_CASE("A packet that was only late is not a lost one") {
    std::vector<uint16_t> arrivals;
    uint64_t lost = 0;
    uint64_t late = 0;
    uint16_t port = 0;
    SUBCASE("swapped with the next") {
        arrivals = {1010, 1012, 1011, 1013}; port = 15135; lost = 0; late = 1;
    }
    SUBCASE("never came") {
        arrivals = {1010, 1012, 1013}; port = 15136; lost = 1; late = 0;
    }
    SUBCASE("came twice, and another one never") {
        arrivals = {1010, 1012, 1011, 1011, 1013, 1015}; port = 15137; lost = 1; late = 2;
    }

    const Wire wire(port);
    Listener listener(stereo(port));
    for (const uint16_t sequence : arrivals) wire.send(kSender, sequence, sequence);
    listener.finish();
    CHECK(listener.statistics().packetsLost == lost);
    CHECK(listener.statistics().outOfOrderPackets == late);
}

TEST_CASE("A packet that comes after its silence is not played as well") {
    // A cushion of three packets, run dry, then a packet that shows two are
    // missing. Their places are filled; when they do come it is too late.
    Wire wire(15133);
    Listener listener(stereo(15133), 3 * 48);

    wire.run(kSender, 1000, 1, 10);
    std::this_thread::sleep_for(milliseconds(20));
    wire.send(kSender, 1012, 13);
    std::this_thread::sleep_for(milliseconds(20));
    wire.send(kSender, 1010, 11);
    wire.send(kSender, 1011, 12);
    // More than a whole jitter buffer, so that a packet left behind in a slot
    // would be found again.
    wire.run(kSender, 1013, 14, 300);

    CHECK(describe(listener.packets()) == "1..10 0x2 13..313");
}

TEST_CASE("A stream that falls silent without losing anything goes on where it was") {
    Wire wire(15134);
    Listener listener(stereo(15134));

    wire.run(kSender, 1000, 1, 50);
    std::this_thread::sleep_for(milliseconds(30));
    wire.run(kSender, 1050, 51, 50);

    CHECK(describe(listener.packets()) == "1..100");
}

// ============================================================================
// Packet time and media clock, sent and received
// ============================================================================

TEST_CASE("A packet time of 0.333 is sixteen samples on the way in") {
    Wire wire(15141, 16);
    Listener listener(stereo(15141, "0.333"));

    wire.run(kSender, 1000, 1, 50);
    wire.run(kSender, 1051, 52, 50);

    CHECK(describe(listener.packets(0, 16)) == "1..50 0x1 52..101");
}

TEST_CASE("The transmitter sends sixteen samples and the reference clock's time") {
    std::string ptime;
    uint16_t port = 0;
    SUBCASE("written 0.333") { ptime = "0.333"; port = 15142; }
    SUBCASE("written 0.33") { ptime = "0.33"; port = 15143; }

    // a=mediaclk:direct with an offset: what the clock shows, plus this.
    struct timespec now{};
    clock_gettime(CLOCK_REALTIME, &now);
    const auto expected = static_cast<uint32_t>(
        static_cast<uint64_t>(now.tv_sec) * 48000 +
        static_cast<uint64_t>(now.tv_nsec) * 48000 / 1000000000ULL + 963214424ULL);
    const std::vector<Sent> packets =
        sentBy(stereo(port, ptime, "a=mediaclk:direct=963214424\r\n"), {}, 10);

    REQUIRE(packets.size() == 10);
    const auto late = static_cast<int32_t>(packets.front().timestamp - expected);
    CHECK(late >= 0);
    CHECK(late < 48000 / 4);
    for (size_t i = 0; i < packets.size(); ++i) {
        CHECK(packets[i].payloadSize == 16 * 2 * 2);
        if (i > 0) CHECK(packets[i].timestamp - packets[i - 1].timestamp == 16u);
    }
}

TEST_CASE("A packet the network does not take is counted as failed and not as sent") {
    // The broadcast address, which a socket has to ask for and this one does not.
    SDPSession sdp = stereo(15146);
    sdp.connectionAddress = "255.255.255.255";
    DeviceRings rings = makeRings(kRingCapacity);
    ChannelMapping mapping;
    mapping.streamID = StreamID::generate();
    mapping.streamChannelCount = sdp.numChannels;
    mapping.deviceChannelCount = sdp.numChannels;
    RTPTransmitter transmitter(sdp, mapping, rings, "127.0.0.1");
    REQUIRE(transmitter.start());
    std::this_thread::sleep_for(milliseconds(100));
    transmitter.stop();
    CHECK(transmitter.getStatistics().malformedPackets > 10);
    CHECK(transmitter.getStatistics().bytesSent == 0);
}

TEST_CASE("The transmitter starts from the reference clock it is given") {
    // Two seconds after the epoch, for ever: 96000 samples, and the offset.
    const std::vector<Sent> packets =
        sentBy(stereo(15144, "1", "a=mediaclk:direct=1000\r\n"),
               [] { return std::optional<uint64_t>(2'000'000'000); }, 5);
    REQUIRE(packets.size() == 5);
    for (size_t i = 0; i < packets.size(); ++i) CHECK(packets[i].timestamp == 97000 + 48 * i);
}

TEST_CASE("A reference clock that locks after the start is followed from then on") {
    // Its time is nowhere near the system clock's: 2 s at the start.
    const auto began = Clock::now();
    const auto reference = [began](Clock::time_point at) {
        return static_cast<uint64_t>(
            2'000'000'000 + std::chrono::duration_cast<std::chrono::nanoseconds>(at - began).count());
    };
    const std::vector<Sent> packets = sentBy(
        stereo(15145, "1", "a=mediaclk:direct=0\r\n"),
        [&]() -> std::optional<uint64_t> {
            const auto now = Clock::now();
            if (now - began < milliseconds(150)) return std::nullopt;
            return reference(now);
        }, 400);
    REQUIRE(packets.size() == 400);

    size_t locked = 0;
    for (size_t i = 1; i < packets.size(); ++i) {
        CHECK(static_cast<uint16_t>(packets[i].sequence - packets[i - 1].sequence) == 1);
        if (packets[i].timestamp - packets[i - 1].timestamp == 48u) continue;
        CHECK(locked == 0);     // once, and between two packets
        locked = i;
    }
    // Locked at 150 ms, looked at every 100 ms.
    REQUIRE(locked > 0);
    CHECK(packets[locked].at - began >= milliseconds(150));
    CHECK(locked <= 300);

    for (size_t i = locked; i < packets.size(); ++i) {
        // Read back after it was sent, so the clock is a little further on.
        const auto shown = static_cast<int64_t>(reference(packets[i].at) * 48 / 1'000'000);
        const int64_t behind = shown - static_cast<int64_t>(packets[i].timestamp);
        CHECK(behind >= -1);
        CHECK(behind < 48000 / 20);
    }
}
