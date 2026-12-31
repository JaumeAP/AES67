//
// TestGrandmaster.cpp
// AES67 Linux PTP daemon
//
// What the port sends, when, and what it answers, on a network and a clock
// that are not there: Tests/support/FakeTransport.h.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Grandmaster.h"
#include "support/CapturedStderr.h"
#include "support/FakeTransport.h"
#include "support/SimulatedPhc.h"

#include <cstdlib>
#include <string>

using namespace AES67;
using namespace AES67::LinuxPtpd;
using namespace AES67::LinuxPtpd::Tests;
using Channel = PtpTransport::Channel;

namespace {

const PTPClockIdentity kSlave = PTPClockIdentity::fromMAC(
    std::array<uint8_t, 6>{0x02, 0x00, 0x00, 0x00, 0x00, 0x99}.data());

/// Three intervals of one second (sec 9.2.6.11, announceReceiptTimeout 3).
constexpr int64_t kListeningMs = 3000;

struct Bench {
    explicit Bench(const GrandmasterConfig& config = {})
        : net(clock), port(net, clock, config) {}

    FakeClock clock;
    FakeTransport net;
    Grandmaster port;
    std::string error;
    bool running = true;
    /// Less than the hour of at() for a machine that has just booted.
    std::chrono::minutes upFor{60};

    static Grandmaster::TimePoint at(int64_t ms) {
        return Grandmaster::TimePoint{} + std::chrono::hours(1) + std::chrono::milliseconds(ms);
    }

    Grandmaster::TimePoint now() const {
        return Grandmaster::TimePoint{} + upFor + std::chrono::milliseconds(net.nowMs);
    }

    /// Until the moment before it would send its first message.
    bool start() {
        port.start(now());
        run(kListeningMs - 1);
        return running && net.sent.empty() && port.role() == PortRole::Listening;
    }

    void run(int64_t ms) {
        for (int64_t i = 0; i < ms && running; ++i) tick(1);
    }

    void tick(int64_t ms) {
        net.nowMs += ms;
        clock.nowNs += static_cast<uint64_t>(ms) * 1000000;
        running = port.tick(now(), error);
    }
};

/// The same with a pulse on the clock's input.
struct PulseBench {
    explicit PulseBench(const GrandmasterConfig& config = {}) : port(net, clock, config, &loop) {}

    SimulatedPhc phc{1757203200123456789ULL};
    ReferenceLoop loop{phc, 100};
    FakeClock clock;
    FakeTransport net{clock};
    Grandmaster port;
    std::string error;

    Grandmaster::TimePoint now() const { return phc.steadyNow(); }

    void run(double seconds) {
        for (int i = 0; i < static_cast<int>(seconds * 200 + 0.5); ++i) {
            phc.advance(5000000);
            net.nowMs += 5;
            clock.nowNs = phc.localNow();
            REQUIRE(port.tick(now(), error));
        }
    }

    /// The clockClass of the last Announce.
    int announcedClass() const {
        const FakeTransport::Sent* announce = net.last(PTPMessageType::Announce);
        return announce == nullptr ? -1 : announce->bytes[48];
    }
};

/// A Delay_Req, or a Pdelay_Req, of a slave.
std::vector<uint8_t> request(PTPMessageType type, uint16_t sequence, uint8_t minorVersion = 0) {
    std::vector<uint8_t> message(type == PTPMessageType::Delay_Req ? 44 : 54, 0);
    message[0] = static_cast<uint8_t>(type);
    message[1] = static_cast<uint8_t>((minorVersion << 4) | 2);
    message[3] = static_cast<uint8_t>(message.size());
    std::memcpy(message.data() + 20, kSlave.id.data(), 8);
    message[29] = 1;
    message[30] = static_cast<uint8_t>(sequence >> 8);
    message[31] = static_cast<uint8_t>(sequence);
    return message;
}

/// Another master of the segment. It is heard only while it announces.
struct OtherMaster {
    uint8_t lastOctet = 0x50;
    uint8_t priority1 = 128;
    uint8_t clockClass = 248;
    uint8_t domain = 0;
    int8_t logInterval = 0;
    uint16_t sequence = 0;

    std::vector<uint8_t> announce() {
        PortContext context;
        const std::array<uint8_t, 6> address{0x02, 0x00, 0x00, 0x00, 0x00, lastOctet};
        context.clockIdentity = PTPClockIdentity::fromMAC(address.data());
        context.domainNumber = domain;
        AnnounceDataset dataset;
        dataset.clockIdentity = context.clockIdentity;
        dataset.priority1 = priority1;
        dataset.clockClass = clockClass;
        std::vector<uint8_t> message(kAnnounceSize);
        buildAnnounce(message.data(), message.size(), context, dataset, sequence++, logInterval);
        return message;
    }

    /// For `seconds`, one a second.
    void over(Bench& bench, int seconds) {
        for (int i = 0; i < seconds; ++i) {
            bench.net.deliver(Channel::General, announce());
            bench.run(1000);
        }
    }
};

/// The box in charge and its standby on one network, 20 s after they started.
struct Pair {
    Pair() : standby(standbyConfig()) {
        standby.net.address[5] = 0x04;
        main.port.start(Bench::at(0));
        standby.port.start(Bench::at(0));
        run(20000);
        REQUIRE(main.port.role() == PortRole::Master);
        REQUIRE(standby.port.role() == PortRole::Passive);
    }

    Bench main;
    Bench standby;
    int bothMs = 0;    ///< of the last run(), with two masters
    int nobodyMs = 0;  ///< and with none

    /// `tickMs` is how often each is called: longer for hours of nothing.
    void run(int64_t ms, bool mainAlive = true, int tickMs = 1) {
        bothMs = nobodyMs = 0;
        for (int64_t i = 0; i < ms; i += tickMs) {
            const size_t fromMain = main.net.sent.size();
            const size_t fromStandby = standby.net.sent.size();
            if (mainAlive) main.tick(tickMs);
            standby.tick(tickMs);
            for (size_t j = fromMain; j < main.net.sent.size(); ++j) {
                standby.net.deliver(Channel::General, main.net.sent[j].bytes);
            }
            for (size_t j = fromStandby; mainAlive && j < standby.net.sent.size(); ++j) {
                main.net.deliver(Channel::General, standby.net.sent[j].bytes);
            }
            const bool mainSends = mainAlive && main.port.role() == PortRole::Master;
            const bool standbySends = standby.port.role() == PortRole::Master;
            bothMs += mainSends && standbySends ? tickMs : 0;
            nobodyMs += !mainSends && !standbySends ? tickMs : 0;
        }
    }

private:
    static GrandmasterConfig standbyConfig() {
        GrandmasterConfig config;
        config.preset = *presetByName("standby");
        return config;
    }
};

}  // namespace

TEST_CASE("Every Sync has the Follow_Up of its own departure, before the next Sync") {
    for (const int64_t delay : {0, 3, 60, 150}) {
        Bench bench;
        bench.net.stampDelayMs = delay;
        INFO("the stamp takes ms ", delay);
        REQUIRE(bench.start());
        bench.run(10000);
        CHECK(bench.net.count(PTPMessageType::Sync) >= 50);
        CHECK(bench.port.counters().syncsWithoutFollowUp == 0);

        const FakeTransport::Sent* sync = nullptr;
        for (const FakeTransport::Sent& message : bench.net.sent) {
            if (message.is(PTPMessageType::Sync)) {
                CHECK(sync == nullptr);
                sync = &message;
            } else if (message.is(PTPMessageType::Follow_Up)) {
                REQUIRE(sync != nullptr);
                CHECK(message.header.sequenceId == sync->header.sequenceId);
                // When it left, in the clock's time: the clock was 1000 s at 0.
                CHECK(timestampOf(message.bytes) ==
                      1000000000000ULL + static_cast<uint64_t>(sync->atMs) * 1000000ULL);
                sync = nullptr;
            }
        }
    }
}

TEST_CASE("The rate is kept while stamps come within the interval") {
    Bench bench;
    REQUIRE(bench.start());
    bench.run(9990);  // short of the ones due at 10 s
    // 8 a second and 1 a second.
    CHECK(bench.net.count(PTPMessageType::Sync) == 80);
    CHECK(bench.net.count(PTPMessageType::Announce) == 10);
}

TEST_CASE("A stamp that is too late is not the next Sync's") {
    Bench bench;
    bench.net.stampDelayMs = 230;  // longer than the 200 ms that are waited
    REQUIRE(bench.start());
    bench.run(1900);
    CHECK(bench.net.count(PTPMessageType::Follow_Up) == 0);
    CHECK(bench.port.counters().syncsWithoutFollowUp == 9);
}

TEST_CASE("Without a stamp there is no Follow_Up, and the slaves are still answered") {
    Bench bench;
    bench.net.stamps = false;
    REQUIRE(bench.start());
    bench.run(100);
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 7));
    bench.run(2);
    CHECK(bench.net.count(PTPMessageType::Delay_Resp) == 1);
    bench.run(1500);
    CHECK(bench.net.count(PTPMessageType::Follow_Up) == 0);
    CHECK(bench.net.count(PTPMessageType::Announce) == 2);
}

TEST_CASE("A Delay_Resp says when the request arrived") {
    Bench bench;
    REQUIRE(bench.start());
    bench.run(500);
    const uint64_t arrived = bench.clock.nowNs;
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 0x1234));
    bench.run(5);
    const FakeTransport::Sent* response = bench.net.last(PTPMessageType::Delay_Resp);
    REQUIRE(response != nullptr);
    CHECK(response->header.sequenceId == 0x1234);
    CHECK(timestampOf(response->bytes) == arrived);
    CHECK(std::memcmp(response->bytes.data() + 44, kSlave.id.data(), 8) == 0);
}

TEST_CASE("Latencies move the stamps to the wire") {
    // sec 7.3.4.2: egressTimestamp = measured + egressLatency,
    // ingressTimestamp = measured - ingressLatency.
    GrandmasterConfig config;
    config.ingressLatencyNs = 265;
    config.egressLatencyNs = 40;
    Bench bench(config);
    REQUIRE(bench.start());
    bench.run(500);
    const uint64_t arrived = bench.clock.nowNs;
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1));
    bench.run(5);
    CHECK(timestampOf(bench.net.last(PTPMessageType::Delay_Resp)->bytes) == arrived - 265);

    const FakeTransport::Sent* followUp = bench.net.last(PTPMessageType::Follow_Up);
    CHECK(timestampOf(followUp->bytes) % 1000000 == 40);
}

TEST_CASE("A request the hardware did not stamp is not answered with another clock") {
    // linuxptp 4 sends PTP 2.1, which the PHY of a Compute Module 5 does not
    // recognise.
    Bench bench;
    REQUIRE(bench.start());
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1, 1));
    bench.run(10);
    CHECK(bench.net.count(PTPMessageType::Delay_Resp) == 0);
    CHECK(bench.port.counters().unstampedRequests == 1);

    // With hardware that stamps it, or with the kernel doing so, it is.
    Bench kernel;
    kernel.net.hardware = false;
    REQUIRE(kernel.start());
    kernel.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1, 1));
    kernel.run(10);
    CHECK(kernel.net.count(PTPMessageType::Delay_Resp) == 1);
}

TEST_CASE("What is sent is PTP 2.0") {
    Bench bench;
    REQUIRE(bench.start());
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1));
    bench.run(2000);
    for (const FakeTransport::Sent& message : bench.net.sent) CHECK(message.bytes[1] == 0x02);
}

TEST_CASE("Peer delay is not answered, and is counted") {
    Bench bench;
    REQUIRE(bench.start());
    bench.net.deliver(Channel::Event, request(PTPMessageType::Pdelay_Req, 1));
    bench.run(10);
    CHECK(bench.port.counters().peerDelayRequests == 1);
    CHECK(bench.net.count(PTPMessageType::Pdelay_Resp) == 0);
    CHECK(bench.net.count(PTPMessageType::Delay_Resp) == 0);
}

TEST_CASE("The clock is read once, to see that it stamps the packets, and not again") {
    // A reading takes 2 ms on a Compute Module 5 and can lose an edge.
    Bench bench;
    REQUIRE(bench.start());
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1));
    bench.run(60000);
    CHECK(bench.clock.reads == 1);
    // sec 13.5.2.1: zero, or an estimate within a second.
    CHECK(timestampOf(bench.net.last(PTPMessageType::Announce)->bytes) == 0);
}

TEST_CASE("Nothing is sent without a link, and all of it again with one") {
    Bench bench;
    REQUIRE(bench.start());
    bench.run(5000);
    bench.net.link = false;
    bench.run(200);
    const size_t before = bench.net.sent.size();
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1));
    bench.run(10000);
    CHECK(bench.net.sent.size() == before);
    CHECK(bench.net.rejoins == 0);

    // The driver has forgotten the stamping, and is not ready at once.
    bench.net.link = true;
    bench.net.rejoinWorks = false;
    bench.run(1000);
    CHECK(bench.net.sent.size() == before);
    bench.net.rejoinWorks = true;
    const size_t syncs = bench.net.count(PTPMessageType::Sync);
    // It listens first, as it did when it started.
    bench.run(kListeningMs - 100);
    CHECK(bench.net.sent.size() == before);
    bench.run(4000);
    CHECK(bench.net.count(PTPMessageType::Sync) >= syncs + 28);
    CHECK(bench.net.count(PTPMessageType::Delay_Resp) == 0);
    CHECK(bench.net.count(PTPMessageType::Announce) >= 8);
}

TEST_CASE("A better master is given way to, and what it leaves is taken") {
    Bench bench;
    bench.port.start(Bench::at(0));
    OtherMaster other;
    other.priority1 = 127;
    other.over(bench, 20);
    CHECK(bench.net.sent.empty());
    CHECK(bench.port.role() == PortRole::Passive);
    REQUIRE(bench.port.inCharge());
    CHECK(bench.port.inCharge()->dataset.priority1 == 127);

    // Its last Announce was a second ago: three intervals after it.
    bench.run(1990);
    CHECK(bench.net.sent.empty());
    bench.run(20);
    CHECK(bench.port.role() == PortRole::Master);
    CHECK(bench.net.count(PTPMessageType::Announce) == 1);
    CHECK(bench.port.inCharge()->dataset.priority1 == 128);
    bench.run(5000);

    // Back: the second Announce makes it a master again (sec 9.3.2.5).
    bench.net.deliver(Channel::General, other.announce());
    bench.run(1000);
    CHECK(bench.port.role() == PortRole::Master);
    bench.net.deliver(Channel::General, other.announce());
    bench.run(2);
    CHECK(bench.port.role() == PortRole::Passive);
    const size_t before = bench.net.sent.size();
    bench.net.deliver(Channel::Event, request(PTPMessageType::Delay_Req, 1));
    other.over(bench, 10);
    CHECK(bench.net.sent.size() == before);
}

TEST_CASE("A worse master is not given way to") {
    for (const bool heardFirst : {true, false}) {
        Bench bench;
        bench.port.start(Bench::at(0));
        OtherMaster other;
        other.priority1 = 129;
        if (!heardFirst) bench.run(5000);
        other.over(bench, 10);
        CHECK(bench.port.role() == PortRole::Master);
        CHECK(bench.net.count(PTPMessageType::Announce) >= 8);
    }
}

TEST_CASE("Of two alike the lower identity is the master") {
    // Ours is b8:27:eb:ff:fe:01:02:03 and theirs begins with 02.
    Bench bench;
    bench.port.start(Bench::at(0));
    OtherMaster{}.over(bench, 5);
    CHECK(bench.port.role() == PortRole::Passive);

    Bench lower;
    lower.net.address = {0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
    lower.port.start(Bench::at(0));
    OtherMaster{}.over(lower, 5);
    CHECK(lower.port.role() == PortRole::Master);
}

TEST_CASE("One Announce silences nobody, and is waited for only a little") {
    OtherMaster other;
    other.priority1 = 1;

    Bench master;
    REQUIRE(master.start());
    master.run(1000);
    master.net.deliver(Channel::General, other.announce());
    master.run(5000);
    CHECK(master.net.count(PTPMessageType::Announce) == 6);

    // Heard just before it would have started: its second is waited for.
    Bench listening;
    REQUIRE(listening.start());
    listening.net.deliver(Channel::General, other.announce());
    listening.run(1400);
    CHECK(listening.net.sent.empty());
    listening.run(200);
    CHECK(listening.port.role() == PortRole::Master);
}

TEST_CASE("A master of another domain, and our own Announce, are no competitors") {
    Bench bench;
    REQUIRE(bench.start());
    OtherMaster elsewhere;
    elsewhere.priority1 = 1;
    elsewhere.domain = 1;
    elsewhere.over(bench, 5);
    CHECK(bench.port.role() == PortRole::Master);

    // Ours, come back through a boundary clock with a better priority.
    OtherMaster relay;
    for (int i = 0; i < 5; ++i) {
        std::vector<uint8_t> message = relay.announce();
        message[47] = 1;
        std::memcpy(message.data() + 53, bench.port.inCharge()->dataset.grandmasterIdentity, 8);
        bench.net.deliver(Channel::General, message);
        bench.run(1000);
    }
    CHECK(bench.port.role() == PortRole::Master);
}

TEST_CASE("A master that announces less often is waited for as long as it says") {
    Bench bench;
    bench.port.start(Bench::at(0));
    OtherMaster slow;
    slow.priority1 = 1;
    slow.logInterval = 1;
    for (int i = 0; i < 3; ++i) {
        bench.net.deliver(Channel::General, slow.announce());
        bench.run(2000);
    }
    bench.run(3900);
    CHECK(bench.port.role() == PortRole::Passive);
    bench.run(200);
    CHECK(bench.port.role() == PortRole::Master);
}

TEST_CASE("The Sync of a master that gives way gets no Follow_Up") {
    Bench bench;
    bench.net.stampDelayMs = 100;
    REQUIRE(bench.start());
    bench.run(1);
    OtherMaster other;
    other.priority1 = 1;
    REQUIRE(bench.net.count(PTPMessageType::Sync) == 1);
    bench.net.deliver(Channel::General, other.announce());
    bench.net.deliver(Channel::General, other.announce());
    bench.run(500);
    CHECK(bench.port.role() == PortRole::Passive);
    CHECK(bench.net.count(PTPMessageType::Follow_Up) == 0);
}

TEST_CASE("The lock decides between two of the same priority") {
    // clockClass comes before the identity: 13 against 248.
    PulseBench bench;
    bench.port.start(bench.now());
    OtherMaster other;
    for (int second = 0; second < 60; ++second) {
        bench.net.deliver(Channel::General, other.announce());
        bench.run(1);
        CHECK((bench.port.role() == PortRole::Master) == (bench.announcedClass() == 13));
    }
    // The pulse is followed while another master is in charge.
    CHECK(bench.port.role() == PortRole::Master);

    bench.phc.pulse = false;
    for (int second = 0; second < 10; ++second) {
        bench.net.deliver(Channel::General, other.announce());
        bench.run(1);
    }
    CHECK(bench.port.role() == PortRole::Passive);
}

TEST_CASE("A standby takes over and gives back") {
    // Switched on at the same instant, which is the worst case: both have
    // heard nobody when they begin.
    Pair boxes;
    CHECK(boxes.standby.net.count(PTPMessageType::Announce) <= 2);
    CHECK(boxes.bothMs <= 1002);

    boxes.run(20000, false);
    CHECK(boxes.standby.port.role() == PortRole::Master);
    CHECK(boxes.nobodyMs <= 3001);

    boxes.main.port.start(Bench::at(boxes.main.net.nowMs));
    boxes.run(20000);
    CHECK(boxes.main.port.role() == PortRole::Master);
    CHECK(boxes.standby.port.role() == PortRole::Passive);
    CHECK(boxes.nobodyMs == 0);
    // Until its second Announce.
    CHECK(boxes.bothMs <= 1002);

    // The first box sends, and the time its Syncs leave does not come back:
    // 2 s until it stops, and three intervals until the standby starts. From
    // then on, until the first tries again, there is one master, and it is the
    // one that works.
    boxes.main.net.stamps = false;
    boxes.run(7000);
    CHECK(boxes.nobodyMs <= 3001);
    CHECK(boxes.standby.port.role() == PortRole::Master);
    boxes.run(50000);
    CHECK(boxes.bothMs == 0);
    CHECK(boxes.nobodyMs == 0);
    CHECK(boxes.standby.port.role() == PortRole::Master);
}

TEST_CASE("The reference is followed whatever becomes of the transmit timestamps") {
    // In ms: at once, later than the next Sync is due, and never.
    for (const int64_t delay : {int64_t{3}, int64_t{130}, int64_t{-1}}) {
        PulseBench bench;
        INFO("the stamp takes ms ", delay);
        bench.net.stamps = delay >= 0;
        bench.net.stampDelayMs = delay;
        bench.port.start(bench.now());
        bench.run(60);
        CHECK(bench.loop.status().locked);
        CHECK(bench.port.status().clockClass == 13);

        bench.phc.pulse = false;
        bench.run(10);
        CHECK_FALSE(bench.loop.status().locked);
        CHECK(bench.loop.status().secondsSinceEdge > 9);
        CHECK(bench.port.status().clockClass == 248);
    }
}

TEST_CASE("A lock ends on time while a transmit timestamp is awaited") {
    // The clock is not to be touched then, and the age of the lock is no
    // matter of the clock.
    GrandmasterConfig patient;
    patient.txTimeoutMs = 60000;
    PulseBench bench{patient};
    bench.port.start(bench.now());
    bench.run(60);
    REQUIRE(bench.loop.status().locked);
    bench.net.stamps = false;
    bench.run(5);
    CHECK_FALSE(bench.loop.status().locked);
    CHECK(bench.announcedClass() == 248);
}

TEST_CASE("Without transmit timestamps it is not the master for ever") {
    Bench bench;
    REQUIRE(bench.start());
    bench.run(5000);
    REQUIRE(bench.port.role() == PortRole::Master);

    // Ten Syncs, of 200 ms each.
    bench.net.stamps = false;
    bench.run(1900);
    CHECK(bench.port.role() == PortRole::Master);
    bench.run(300);
    CHECK(bench.port.role() == PortRole::Listening);
    const size_t before = bench.net.sent.size();
    // Twice as long as at the start: whoever takes over waits as long as this
    // port did, and is believed after its second Announce.
    bench.run(2 * kListeningMs - 200);
    CHECK(bench.net.sent.size() == before);

    CHECK(bench.port.status().syncsFailing);

    // Alone it tries again, and one stamp is enough.
    bench.net.stamps = true;
    bench.run(1000);
    CHECK(bench.port.role() == PortRole::Master);
    CHECK(bench.net.count(PTPMessageType::Follow_Up) > 0);
    CHECK_FALSE(bench.port.status().syncsFailing);
    bench.run(20000);
    CHECK(bench.port.role() == PortRole::Master);
    OtherMaster worse;
    worse.priority1 = 200;
    worse.over(bench, 5);
    CHECK(bench.port.role() == PortRole::Master);
}

TEST_CASE("Without transmit timestamps any master there is is better") {
    Bench bench;
    REQUIRE(bench.start());
    OtherMaster worse;
    worse.priority1 = 200;
    bench.net.stamps = false;
    worse.over(bench, 5);
    CHECK(bench.port.role() == PortRole::Passive);
    const size_t before = bench.net.sent.size();
    worse.over(bench, 30);
    CHECK(bench.net.sent.size() == before);

    // With the link everything starts anew, stamps included.
    bench.net.link = false;
    bench.run(500);
    bench.net.link = true;
    bench.net.stamps = true;
    worse.over(bench, 6);
    CHECK(bench.port.role() == PortRole::Master);
    CHECK_FALSE(bench.port.status().syncsFailing);
}

TEST_CASE("After the link was away the first wait is a minute, also just after boot") {
    // The steady clock counts from boot, so the second stop comes before it has
    // reached the first wait.
    Bench bench;
    bench.upFor = std::chrono::minutes(0);
    REQUIRE(bench.start());
    OtherMaster worse;
    worse.priority1 = 200;
    bench.net.stamps = false;
    worse.over(bench, 5);
    REQUIRE(bench.port.role() == PortRole::Passive);

    bench.net.link = false;
    bench.run(500);
    bench.net.link = true;
    // It listens, is the master for ten Syncs, and gives way again.
    worse.over(bench, 8);
    REQUIRE(bench.port.role() == PortRole::Passive);
    REQUIRE(bench.port.status().syncsFailing);

    bench.net.stamps = true;
    worse.over(bench, 50);
    CHECK(bench.port.role() == PortRole::Passive);
    worse.over(bench, 10);
    CHECK(bench.port.role() == PortRole::Master);
}

TEST_CASE("Each stop has a wait of its own, longer unless it worked for long") {
    // Alone, so it stops, tries again after six seconds and works from then
    // on, long before the first minute is over.
    Bench bench;
    REQUIRE(bench.start());
    OtherMaster worse;
    worse.priority1 = 200;
    bench.net.stamps = false;
    worse.over(bench, 5);
    REQUIRE(bench.port.role() == PortRole::Passive);
    bench.net.stamps = true;
    worse.over(bench, 65);
    REQUIRE(bench.port.role() == PortRole::Master);

    SUBCASE("a stop within the first minute of work: two, counted from this stop") {
        bench.run(30000);
        bench.net.stamps = false;
        worse.over(bench, 5);
        REQUIRE(bench.port.role() == PortRole::Passive);
        bench.net.stamps = true;
        worse.over(bench, 110);
        CHECK(bench.port.role() == PortRole::Passive);
        worse.over(bench, 12);
        CHECK(bench.port.role() == PortRole::Master);
    }
    SUBCASE("a stop after more than a minute of work: one again") {
        bench.run(80000);
        bench.net.stamps = false;
        worse.over(bench, 5);
        REQUIRE(bench.port.role() == PortRole::Passive);
        bench.net.stamps = true;
        worse.over(bench, 50);
        CHECK(bench.port.role() == PortRole::Passive);
        worse.over(bench, 12);
        CHECK(bench.port.role() == PortRole::Master);
    }
}

TEST_CASE("Every end of the mastership is in the log, and a try that fails is not") {
    const std::string ended = "10 Syncs in a row not sent or not stamped: no longer the master, ";
    Bench bench;
    REQUIRE(bench.start());
    const CapturedStderr log;
    bench.net.stamps = false;
    bench.run(2500);
    CHECK(log.count(ended + "and for 1 min any other one is given way to") == 1);
    // Alone it tries again after six seconds, and stops two seconds later.
    bench.run(9000);
    CHECK(bench.port.counters().syncsWithoutFollowUp == 20);
    CHECK(log.count(ended) == 1);

    // It works for a while, and stops again before the minute is over.
    bench.net.stamps = true;
    bench.run(10000);
    CHECK(bench.port.role() == PortRole::Master);
    bench.net.stamps = false;
    bench.run(2500);
    CHECK(bench.port.role() == PortRole::Listening);
    // It has had nobody to give way to, so the wait is no longer.
    CHECK(log.count(ended + "and for 1 min any other one is given way to") == 2);
    CHECK(log.count(ended) == 2);
}

TEST_CASE("Alone, the wait does not grow, so a standby switched on later is not waited on") {
    Bench bench;
    REQUIRE(bench.start());
    bench.net.stamps = false;
    bench.run(600000);
    OtherMaster worse;
    worse.priority1 = 200;
    worse.over(bench, 5);
    REQUIRE(bench.port.role() == PortRole::Passive);
    bench.net.stamps = true;
    // The first wait, and no more than that.
    worse.over(bench, 62);
    CHECK(bench.port.role() == PortRole::Master);
}

TEST_CASE("Syncs lost before a passive spell do not count after it") {
    Bench bench;
    REQUIRE(bench.start());
    bench.run(5000);
    REQUIRE(bench.port.role() == PortRole::Master);
    bench.net.stamps = false;
    bench.run(1200);
    const uint64_t before = bench.port.counters().syncsWithoutFollowUp;
    REQUIRE(before >= 5);
    REQUIRE(bench.port.role() == PortRole::Master);

    OtherMaster better;
    better.priority1 = 1;
    // Two Announces at once, so that no more Syncs are lost before it counts.
    bench.net.deliver(Channel::General, better.announce());
    bench.net.deliver(Channel::General, better.announce());
    bench.run(1);
    REQUIRE(bench.port.role() == PortRole::Passive);
    const uint64_t passive = bench.port.counters().syncsWithoutFollowUp;
    while (bench.port.role() != PortRole::Master) bench.run(1);
    bench.run(1200);
    CHECK(bench.port.counters().syncsWithoutFollowUp >= passive + 5);
    CHECK(bench.port.role() == PortRole::Master);
}

TEST_CASE("Syncs that cannot be sent end the mastership as those without a stamp do") {
    // The Announces go out by the other socket, and would keep everybody else
    // quiet.
    Bench bench;
    REQUIRE(bench.start());
    bench.run(5000);
    bench.net.eventsGoOut = false;
    bench.run(1500);
    CHECK(bench.port.role() == PortRole::Listening);
    CHECK(bench.port.counters().syncsWithoutFollowUp == 10);
    CHECK(bench.port.status().syncsFailing);
}

TEST_CASE("A main box that lost its timestamps for a moment takes its place back") {
    Pair boxes;
    boxes.main.net.stamps = false;
    boxes.run(2500);
    boxes.main.net.stamps = true;
    boxes.run(10000);
    CHECK(boxes.standby.port.role() == PortRole::Master);
    // A minute after it stopped, which was two seconds into it.
    boxes.run(47000);
    CHECK(boxes.standby.port.role() == PortRole::Master);
    boxes.run(4000);
    CHECK(boxes.main.port.role() == PortRole::Master);
    CHECK(boxes.standby.port.role() == PortRole::Passive);
    CHECK(boxes.bothMs <= 1002);
    boxes.run(600000, true, 25);
    CHECK(boxes.nobodyMs == 0);
    CHECK(boxes.bothMs == 0);

    // It is the first wait again, after ten minutes without a fault.
    boxes.main.net.stamps = false;
    boxes.run(2500);
    boxes.main.net.stamps = true;
    boxes.run(62000);
    CHECK(boxes.main.port.role() == PortRole::Master);
}

TEST_CASE("A main box whose timestamps are gone for good tries ever less often") {
    Pair boxes;
    boxes.main.net.stamps = false;
    boxes.run(10000);
    REQUIRE(boxes.standby.port.role() == PortRole::Master);

    // Until each try, in minutes; and what each costs: ten Syncs of 200 ms, one
    // second of it with two masters, and then three without any.
    std::vector<int64_t> tries;
    while (tries.size() < 8) {
        int64_t waited = 8000;  // the 10 s from the start of the last, less its 2 s
        while (boxes.main.port.role() != PortRole::Master) {
            boxes.run(25, true, 25);
            waited += 25;
            REQUIRE(waited < 3700000);
        }
        tries.push_back((waited + 30000) / 60000);
        boxes.run(10000);
        CHECK(boxes.bothMs <= 1002);
        CHECK(boxes.nobodyMs <= 3001);
        CHECK(boxes.main.port.role() == PortRole::Passive);
        CHECK(boxes.standby.port.role() == PortRole::Master);
    }
    CHECK(tries == std::vector<int64_t>{1, 2, 4, 8, 16, 32, 60, 60});

    // With its stamps again it does not need more than the longest.
    boxes.main.net.stamps = true;
    boxes.run(3600000, true, 25);
    CHECK(boxes.main.port.role() == PortRole::Master);
    CHECK_FALSE(boxes.main.port.status().syncsFailing);
}

TEST_CASE("The preset changes while it runs, and the lock stays") {
    PulseBench bench;
    bench.port.start(bench.now());
    bench.run(60);
    REQUIRE(bench.announcedClass() == 13);
    const int steerings = bench.phc.steps;

    const size_t change = bench.net.sent.size();
    bench.port.reconfigure(*presetByName("tight"), bench.now());
    bench.run(10);

    size_t syncs = 0;
    for (size_t i = 1; i < bench.net.sent.size(); ++i) {
        const FakeTransport::Sent& message = bench.net.sent[i];
        const bool after = i >= change;
        if (message.is(PTPMessageType::Sync)) {
            CHECK(message.header.logMessageInterval == (after ? -4 : -3));
            syncs += after ? 1 : 0;
        }
        if (after && message.is(PTPMessageType::Announce)) CHECK(message.bytes[48] == 13);
    }
    CHECK(syncs >= 159);
    CHECK(syncs <= 161);
    CHECK(bench.loop.status().locked);
    CHECK(bench.phc.steps == steerings);

    // Not a number out of its sequence, for any type.
    for (const PTPMessageType type : {PTPMessageType::Sync, PTPMessageType::Announce}) {
        uint16_t next = 0;
        for (const FakeTransport::Sent& message : bench.net.sent) {
            if (message.is(type)) CHECK(message.header.sequenceId == next++);
        }
    }
}

TEST_CASE("Whatever the state, no Announce says that the time is TAI") {
    // ptpTimescale is bit 3 of octet 7 (sec 13.3.2.6, Table 20), and must be
    // clear with class 13 (sec 7.6.2.4, Table 5). With 248 it could be either;
    // the time is the same one, so the flag is too.
    PulseBench bench;
    bench.port.start(bench.now());
    const auto announced = [&bench](int clockClass, int timeSource) {
        const FakeTransport::Sent* announce = bench.net.last(PTPMessageType::Announce);
        REQUIRE(announce != nullptr);
        CHECK(announce->bytes[48] == clockClass);
        CHECK(announce->bytes[63] == timeSource);
        CHECK((announce->bytes[7] & 0x08) == 0);
    };

    // Never locked.
    bench.run(5);
    REQUIRE_FALSE(bench.loop.status().locked);
    announced(248, 0xA0);

    bench.run(55);
    REQUIRE(bench.loop.status().locked);
    announced(13, 0x90);

    // The pulse gone, and the frequency held. Not class 14: that one promises
    // a holdover within a specification, and this clock has none.
    bench.phc.pulse = false;
    bench.run(10);
    REQUIRE_FALSE(bench.loop.status().locked);
    announced(248, 0xA0);

    for (const FakeTransport::Sent& message : bench.net.sent) CHECK(message.bytes[7] == 0);
}

TEST_CASE("The status is what is announced, or would be") {
    PulseBench bench;
    bench.port.start(bench.now());
    bench.run(60);
    PortStatus status = bench.port.status();
    CHECK(status.role == PortRole::Master);
    CHECK(status.clockClass == 13);
    CHECK(status.reference.locked);
    CHECK(status.profileName == "aes67");
    REQUIRE(status.inCharge);
    CHECK(status.inCharge->grandmasterId() == status.clockIdentity);
    CHECK(status.inCharge->dataset.clockClass == 13);
    CHECK(status.counters.announces == bench.net.count(PTPMessageType::Announce));

    bench.net.link = false;
    bench.run(1);
    status = bench.port.status();
    CHECK(status.role == PortRole::NoLink);
    CHECK_FALSE(status.inCharge);
    CHECK(status.clockClass == 248);
    CHECK(status.reference.state() == ClockSourceState::Waiting);
}

TEST_CASE("Turned into a standby it leaves the network to the other master") {
    Bench bench;
    bench.port.start(Bench::at(0));
    OtherMaster other;
    other.priority1 = 150;
    other.over(bench, 5);
    REQUIRE(bench.port.role() == PortRole::Master);

    bench.port.reconfigure(*presetByName("standby"), Bench::at(bench.net.nowMs));
    const size_t before = bench.net.sent.size();
    other.over(bench, 5);
    CHECK(bench.port.role() == PortRole::Passive);
    CHECK(bench.net.sent.size() == before);
}

TEST_CASE("Another clock behind the same interface is noticed when the link returns") {
    Bench bench;
    REQUIRE(bench.start());
    bench.run(1000);
    bench.net.link = false;
    bench.run(1000);
    bench.net.stampOffsetNs = 5000000000LL;
    bench.net.link = true;
    bench.run(kListeningMs + 1000);
    CHECK_FALSE(bench.running);
}

TEST_CASE("A lock does not outlive the carrier") {
    // The clock in the PHY stands still without one, and its edges are the
    // same old time again and again.
    PulseBench bench;
    bench.port.start(bench.now());
    bench.run(60);
    REQUIRE(bench.announcedClass() == 13);

    bench.net.link = false;
    bench.phc.carrier = false;
    bench.run(0.2);
    CHECK_FALSE(bench.loop.status().locked);
    bench.run(20);
    CHECK(bench.loop.status().secondsSinceEdge > 19);

    bench.net.link = true;
    bench.phc.carrier = true;
    const size_t before = bench.net.sent.size();
    bench.run(5);
    CHECK(bench.net.sent.size() > before);
    CHECK(bench.announcedClass() == 248);
    bench.run(60);
    CHECK(bench.announcedClass() == 13);
    CHECK(bench.phc.arms == 0);
}

TEST_CASE("A pulse the driver has forgotten is asked for when the link returns") {
    PulseBench bench;
    bench.port.start(bench.now());
    bench.run(60);
    bench.net.link = false;
    bench.phc.carrier = false;
    bench.phc.armed = false;
    bench.run(5);
    CHECK(bench.phc.arms == 0);
    bench.net.link = true;
    bench.phc.carrier = true;
    bench.run(60);
    CHECK(bench.phc.arms == 1);
    CHECK(bench.announcedClass() == 13);
}

TEST_CASE("A clock that does not stamp the packets stops the daemon") {
    for (const int64_t offset : {5000000000LL, -5000000000LL}) {
        Bench bench;
        bench.net.stampOffsetNs = offset;
        REQUIRE(bench.start());
        bench.run(1000);
        CHECK_FALSE(bench.running);
        CHECK(bench.error.find("not the clock that stamps") != std::string::npos);
        CHECK(bench.net.count(PTPMessageType::Follow_Up) == 0);
    }
}
