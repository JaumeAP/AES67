//
// TestPTPSlave.cpp
// AES67 macOS Driver
//
// What a slave computes from the messages it is given, against IEEE
// 1588-2008: whom it follows, which messages it takes, the offset and the path
// delay. The slave is never started, so there is no socket, no thread and no
// clock: messages go in through deliverMessage() with the times each case
// chooses, and the state comes out through the getters.
//
// What a running one does as time goes by is TestPTPDelayExchange's, and the
// grandmaster this driver is meant to follow is TestPTPMasterBoxInterop's.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "support/Loopback.h"
#include "support/PtpMessages.h"

#include "NetworkEngine/NetworkInterfaceDetection.h"
#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPSlave.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <vector>

using namespace AES67;
using namespace AES67::Testing;

namespace {

constexpr ClockId kMasterClockId{0x04, 0xE9, 0xE5, 0xFF, 0xFE, 0x12, 0x34, 0x56};
// A second grandmaster, for the comparisons that need two.
constexpr ClockId kOtherClockId{0x00, 0x1D, 0xC1, 0xFF, 0xFE, 0xAA, 0xBB, 0xCC};

constexpr uint8_t kClockClassLocked = 13;
constexpr uint8_t kClockClassFree = 248;

PTPSlaveConfig slaveConfig() {
    PTPSlaveConfig config;
    config.domain = 0;
    config.interfaceName = TestSupport::kLoopbackInterface;
    return config;
}

/// Follows the master and asks for its first delay (sequence 1), with one Sync
/// that took `masterToSlaveNs` by the two clocks. Returns when it asked, t3.
uint64_t askedOver(PTPSlave& slave, uint64_t masterToSlaveNs) {
    deliverMaster(slave, announce(kMasterClockId, kClockClassFree));
    deliverSyncPair(slave, kMasterClockId, 1, 1000000000ULL, 1000000000ULL + masterToSlaveNs);
    constexpr uint64_t kT3 = 1500000000ULL;
    REQUIRE(slave.beginDelayReq([] { return kT3; }).has_value());
    return kT3;
}

} // namespace

TEST_CASE("gPTP traffic on the same domain is left alone") {
    // majorSdoId 1 is 802.1AS. Same wire, same domain number, another
    // profile: following it would be following a clock this driver has no
    // business on.
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, announce(kMasterClockId, kClockClassLocked, 128, 128, 0,
                                  kAccuracyUnknown, kVarianceUnknown, 1,
                                  /*majorSdoId=*/1));

    CHECK(slave.getSdoIdMismatchCount() == 2);
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
}

TEST_CASE("With no master chosen there is nothing to synchronise to") {
    // IEEE 1588-2008 sec 9.5.4: the messages used are the parent's, and the
    // parent is whoever the Announce messages elected. Before one, nobody.
    PTPSlave slave(slaveConfig());
    deliverSyncPair(slave, kMasterClockId, 7, 1000000000ULL, 1001100000ULL);
    deliverGeneral(slave, delayResp(kMasterClockId, 3, 1000200000ULL, slave.getPortIdentity()));

    CHECK(slave.getOffsetNs() == 0);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 0);
    CHECK(slave.getAdvertisedDelayReqIntervalMs() == 0);
}

TEST_CASE("Only the chosen master's Sync and Follow_Up move the offset") {
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, announce(kMasterClockId, kClockClassLocked));
    deliverSyncPair(slave, kMasterClockId, 7, 1000000000ULL, 1000005000ULL);
    REQUIRE(slave.getOffsetNs() == 5000);

    // Another clock of the domain, half a second out.
    deliverSyncPair(slave, kOtherClockId, 8, 1000000000ULL, 1500000000ULL);
    CHECK(slave.getOffsetNs() == 5000);

    // The same clock's second port is another master as well.
    deliverSyncPair(slave, kMasterClockId, 9, 1000000000ULL, 1500000000ULL, 2);
    CHECK(slave.getOffsetNs() == 5000);

    // The Follow_Up has to come from the Sync's sender: the sequence alone
    // says nothing, every master counts its own.
    deliverEvent(slave, sync(kMasterClockId, 10), 2000005000ULL);
    deliverGeneral(slave, followUp(kOtherClockId, 10, 1000000000ULL));
    CHECK(slave.getOffsetNs() == 5000);
    // And the right one still finds its Sync waiting.
    deliverGeneral(slave, followUp(kMasterClockId, 10, 2000000000ULL));
    CHECK(slave.getOffsetNs() == 5000);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 2);
}

TEST_CASE("One forged Announce changes nothing, two make a master") {
    // sec 9.3.2.5. The best clock imaginable, announcing every 32 s: taken at
    // its first word it would hold the port for 96 s with every Sync of the
    // real master refused.
    PTPSlave slave(slaveConfig());
    deliverGeneral(slave, announce(kMasterClockId, kClockClassLocked));
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
    deliverGeneral(slave, announce(kMasterClockId, kClockClassLocked));
    REQUIRE(diagnosticsOf(slave).isConnected);
    const std::string first = slave.getGrandmasterID();

    const Message forged = announce(kOtherClockId, 6, 0, 128, 5);
    deliverGeneral(slave, forged);
    CHECK(slave.getGrandmasterID() == first);
    deliverSyncPair(slave, kMasterClockId, 1, 1000000000ULL, 1000005000ULL);
    CHECK(slave.getOffsetNs() == 5000);

    deliverGeneral(slave, forged);
    CHECK(slave.getGrandmasterID() != first);
}

TEST_CASE("A lock does not outlive the Syncs it came from") {
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, announce(kMasterClockId, kClockClassLocked));
    for (uint16_t i = 0; i < 8; ++i) {
        const uint64_t t1 = 1000000000ULL + i * 125000000ULL;
        deliverSyncPair(slave, kMasterClockId, i, t1, t1 + 5000);
    }
    REQUIRE(slave.isLocked());

    // Syncs 125 ms apart: a second without one is the least that is waited.
    const auto now = std::chrono::steady_clock::now();
    slave.expireStaleLock(now + std::chrono::milliseconds(500));
    CHECK(slave.isLocked());
    slave.expireStaleLock(now + std::chrono::milliseconds(1500));
    CHECK_FALSE(slave.isLocked());
    CHECK(slave.getOffsetNs() == 5000);
    CHECK(diagnosticsOf(slave).isConnected);
}

TEST_CASE("A named interface with no address is not one to start on") {
    PTPSlaveConfig config = slaveConfig();
    config.interfaceName = "nope0";
    config.eventPort = 20361;
    config.generalPort = 20362;
    PTPSlave slave(config);
    CHECK_FALSE(slave.start());

    config.interfaceName = TestSupport::kLoopbackInterface;
    PTPSlave onLoopback(config);
    CHECK(onLoopback.start());
}

TEST_CASE("A slave with no named interface starts on whichever can carry PTP") {
    PTPSlaveConfig config = slaveConfig();
    config.interfaceName.clear();
    config.eventPort = 20365;
    config.generalPort = 20366;
    PTPSlave slave(config);
    // With none there is nothing to join, and the next start looks again.
    CHECK(slave.start() == !NetworkInterfaceDetection::ptpStartInterface("").empty());
}

TEST_CASE("A stopped slave has forgotten the masters it heard") {
    PTPSlaveConfig config = slaveConfig();
    config.eventPort = 20363;
    config.generalPort = 20364;
    PTPSlave slave(config);
    REQUIRE(slave.start());
    deliverMaster(slave, announce(kMasterClockId, kClockClassLocked));
    CHECK(diagnosticsOf(slave).isConnected);
    slave.stop();
    // One Announce is no master again (sec 9.3.2.5).
    deliverGeneral(slave, announce(kMasterClockId, kClockClassLocked));
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
}

TEST_CASE("A start counts from zero, all of it") {
    PTPSlaveCounters counts;
    counts.sync = 1;
    counts.sdoIdMismatch = 2;
    counts.pdelayReqSent = 3;
    counts.pdelayResp = 4;
    counts.pdelayRespFollowUp = 5;
    counts.pdelayReqAnswered = 6;
    counts.resetForStart();
    for (const int left : {counts.sync.load(), counts.sdoIdMismatch.load(),
                           counts.pdelayReqSent.load(), counts.pdelayResp.load(),
                           counts.pdelayRespFollowUp.load(), counts.pdelayReqAnswered.load()}) {
        CHECK(left == 0);
    }
}

TEST_CASE("A master 255 steps away is not one") {
    constexpr ClockId kRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, relayedBy(announce(kMasterClockId, 6), kRelay, 255));
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
    deliverMaster(slave, relayedBy(announce(kMasterClockId, 6), kRelay, 254));
    CHECK(diagnosticsOf(slave).isConnected);
}

TEST_CASE("A new master's offset is not averaged with the last one's") {
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, announce(kMasterClockId, kClockClassFree));
    deliverSyncPair(slave, kMasterClockId, 1, 1000000000ULL, 1000008000ULL);
    // The Sync of the old master is left without its Follow_Up.
    deliverEvent(slave, sync(kMasterClockId, 2), 2000008000ULL);

    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    deliverGeneral(slave, followUp(kMasterClockId, 2, 2000000000ULL));
    deliverSyncPair(slave, kOtherClockId, 5, 3000000000ULL, 3000002000ULL);
    CHECK(slave.getOffsetNs() == 2000);
}

TEST_CASE("The quality of a lost master is not reported any more") {
    PTPSlave slave(slaveConfig());
    const auto describesNobody = [&] {
        const PTPDiagnostics diag = diagnosticsOf(slave);
        return slave.getClockClass() == 255 && slave.getClockAccuracy() == 0xFE &&
               diag.clockClass == 255 && diag.clockAccuracy == 0xFE &&
               slave.getGrandmasterID().empty() && diag.masterClockID.empty();
    };
    CHECK(describesNobody());

    const Message good = announce(kMasterClockId, 6, 128, 128, 0, 0x21);
    deliverMaster(slave, good);
    CHECK_FALSE(describesNobody());
    CHECK(slave.getClockAccuracy() == 0x21);

    // From 255 steps away it is no master (sec 9.3.2.5), and there is no other.
    deliverGeneral(slave, relayedBy(good, kMasterClockId, 255));
    CHECK(describesNobody());
}

TEST_CASE("Whoever takes the measurements is told when their master is gone") {
    // Measurements come with each Sync, and a master that is gone sends none:
    // without this the consumer keeps its lock at the last offset for ever.
    PTPSlave slave(slaveConfig());
    std::vector<PTPMeasurement> taken;
    slave.setMeasurementCallback([&](const PTPMeasurement& m) {
        taken.push_back(m);
        (void)slave.getGrandmasterID();  // must not find a mutex held
    });

    deliverMaster(slave, announce(kMasterClockId, kClockClassFree));
    CHECK(taken.empty());
    for (uint16_t i = 1; i <= 8; ++i) {
        deliverSyncPair(slave, kMasterClockId, i, i * 1000000000ULL, i * 1000000000ULL + 5000);
    }
    REQUIRE(slave.isLocked());
    REQUIRE(taken.size() == 8);
    CHECK(taken.back().valid);
    CHECK(taken.back().offsetFromMasterNs == 5000);

    // Replaced by a better one.
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    REQUIRE(taken.size() == 9);
    CHECK_FALSE(taken.back().valid);
    CHECK(taken.back().offsetFromMasterNs == 0);
    CHECK_FALSE(slave.isLocked());

    // Lost altogether, both of them no longer usable: once, not at each
    // Announce that finds nobody.
    deliverSyncPair(slave, kOtherClockId, 1, 9000000000ULL, 9000005000ULL);
    REQUIRE(taken.back().valid);
    constexpr ClockId kRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    deliverGeneral(slave,
                   relayedBy(announce(kMasterClockId, kClockClassFree), kMasterClockId, 255));
    deliverGeneral(slave,
                   relayedBy(announce(kOtherClockId, kClockClassLocked), kOtherClockId, 255));
    CHECK_FALSE(taken.back().valid);
    CHECK(taken.back().clockClass == 255);
    CHECK(taken.back().clockAccuracy == 0xFE);
    CHECK(taken.size() == 11);
    deliverGeneral(slave, announce(kRelay, kClockClassFree));
    CHECK(taken.size() == 11);
}

namespace {

constexpr int64_t kSecond = 1000000000;
/// 2026 by this machine's clock.
constexpr int64_t kNow = 1780000000 * kSecond;
constexpr int64_t kSyncEvery = kSecond / 8;

/// A slave and the master it follows, whose clocks are arithmetic: this
/// machine's is `ahead` of the master's and `ppm` faster. Sync goes out every
/// 125 ms and a Delay_Req after every second one, over `path` each way.
struct Pair {
    explicit Pair(int64_t aheadNs, double drift = 0.0) : slave(slaveConfig()), ahead(aheadNs), ppm(drift) {
        deliverMaster(slave, announce(kMasterClockId, kClockClassLocked));
    }

    int64_t offsetAt(int64_t sinceStart) const {
        return ahead + std::llround(ppm * 1e-6 * static_cast<double>(sinceStart));
    }
    /// The offset of the last Sync as it arrived.
    int64_t truth() const { return offsetAt(at); }
    /// This machine's clock, in nanoseconds, when `sinceStart` have gone by.
    uint64_t here(int64_t sinceStart) const {
        return static_cast<uint64_t>(master + sinceStart + offsetAt(sinceStart));
    }
    uint64_t there(int64_t sinceStart) const { return static_cast<uint64_t>(master + sinceStart); }

    void sync(int64_t late = 0) {
        ++sequence;
        at += kSyncEvery;
        deliverSyncPair(slave, kMasterClockId, sequence, there(at - path),
                        here(at) + static_cast<uint64_t>(late));
    }
    /// A request 100 ms after the last Sync, and its answer.
    void delay() {
        const int64_t asked = at + kSyncEvery * 4 / 5;
        if (!slave.beginDelayReq([&] { return here(asked); })) return;
        ++requests;
        deliverGeneral(slave, delayResp(kMasterClockId, requests, there(asked + path),
                                        slave.getPortIdentity()));
    }
    void run(int syncs) {
        for (int i = 0; i < syncs; ++i) {
            sync();
            if (i % 2 == 1) delay();
        }
    }

    PTPSlave slave;
    int64_t ahead;
    double ppm;
    int64_t path{50000};
    int64_t master{kNow};  ///< its clock at the start
    int64_t at{0};
    uint16_t sequence{0};
    uint16_t requests{0};
};

}  // namespace

TEST_CASE("It locks to a master of any timescale, and gives that timescale") {
    int64_t ahead = 0;
    int64_t masterStart = kNow;
    SUBCASE("this machine's own") {}
    SUBCASE("TAI") { ahead = -37 * kSecond; }
    SUBCASE("37 s behind") { ahead = 37 * kSecond; }
    SUBCASE("a clock that was at zero when it was switched on") {
        ahead = kNow;
        masterStart = kSecond;
    }

    Pair pair(ahead);
    pair.master = masterStart;
    pair.run(7);
    CHECK_FALSE(pair.slave.isLocked());
    pair.run(1);
    CHECK(pair.slave.isLocked());
    pair.run(1);
    CHECK(pair.slave.getMeanPathDelayNs() == pair.path);
    CHECK(pair.slave.getOffsetNs() == ahead);
    // Which is the master's time, to the nanosecond.
    CHECK(pair.here(pair.at) - static_cast<uint64_t>(pair.slave.getOffsetNs()) ==
          pair.there(pair.at));
    // How well it follows is another figure, and it is on the diagnostics.
    CHECK(pair.slave.offset().read().deviationNs == 0);
    CHECK(diagnosticsOf(pair.slave).offsetNs == ahead);
    pair.sync(20000);
    const std::optional<int64_t> deviation = pair.slave.offset().read().deviationNs;
    CHECK(deviation > 0);
    CHECK(deviation < 20000);
    CHECK(diagnosticsOf(pair.slave).offsetStdDev == static_cast<double>(deviation.value_or(-1)));
}

TEST_CASE("200 ppm between the clocks bias neither the offset nor the delay") {
    for (const double ppm : {200.0, -200.0}) {
        CAPTURE(ppm);
        Pair pair(-37 * kSecond, ppm);
        pair.run(200);
        REQUIRE(pair.slave.isLocked());
        int64_t worst = 0;
        for (int i = 0; i < 2000; ++i) {
            pair.run(2);
            REQUIRE(pair.slave.isLocked());
            worst = std::max<int64_t>(worst, std::llabs(pair.slave.getOffsetNs() - pair.truth()));
        }
        CHECK(worst <= 20);  // the 50 us of the path drift too, by 10 ns
        CHECK(std::llabs(pair.slave.getMeanPathDelayNs() - pair.path) <= 20);
        CHECK(pair.slave.getFrequencyDriftPpb() == doctest::Approx(ppm * 1000).epsilon(0.001));
    }
}

TEST_CASE("A clock that is set is left, and followed again from where it is") {
    int64_t step = 0;
    SUBCASE("forward") { step = 5 * kSecond; }
    SUBCASE("back") { step = -5 * kSecond; }
    SUBCASE("by milliseconds") { step = -3000000; }
    // The same identity, back before its Announce is missed.
    bool ofTheMaster = false;
    SUBCASE("a master that starts again at zero") { step = kNow - kSecond; ofTheMaster = true; }

    Pair pair(-37 * kSecond, 50.0);
    std::vector<PTPMeasurement> taken;
    pair.slave.setMeasurementCallback([&](const PTPMeasurement& m) { taken.push_back(m); });
    pair.run(100);
    REQUIRE(pair.slave.isLocked());
    const int64_t before = pair.ahead;
    const double drift = pair.slave.getFrequencyDriftPpb();

    // The step falls inside a delay exchange: the request left before it.
    REQUIRE(pair.slave.beginDelayReq([&] { return pair.here(pair.at + 1000); }).has_value());
    ++pair.requests;
    pair.ahead += step;
    if (ofTheMaster) pair.master -= step;
    taken.clear();
    pair.run(3);
    CHECK_FALSE(pair.slave.isLocked());
    // Every Sync is told of, and with the new offset, that it is not locked.
    CHECK(taken.size() == 3);
    for (const PTPMeasurement& m : taken) {
        CHECK(m.locked == (std::llabs(m.offsetFromMasterNs - before) < 1000000));
    }
    pair.run(5);
    CHECK(pair.slave.isLocked());
    CHECK(std::llabs(pair.slave.getOffsetNs() - pair.truth()) <= 20);
    CHECK(std::llabs(pair.slave.getMeanPathDelayNs() - pair.path) <= 20);
    // A step is no drift.
    CHECK(pair.slave.getFrequencyDriftPpb() == doctest::Approx(drift).epsilon(0.01));
}

TEST_CASE("While a step may be a queue it is locked and gives no offset to go by") {
    Pair pair(-37 * kSecond);
    std::vector<PTPMeasurement> taken;
    pair.slave.setMeasurementCallback([&](const PTPMeasurement& m) { taken.push_back(m); });
    pair.run(100);
    REQUIRE(pair.slave.offset().lockedOffsetNs().has_value());
    pair.ahead += 5000000;
    taken.clear();
    pair.run(7);
    REQUIRE(taken.size() == 7);
    for (size_t i = 0; i < taken.size(); ++i) {
        CAPTURE(i);
        CHECK(taken[i].locked);
        CHECK(taken[i].inDoubt == (i >= 2));
    }
    CHECK(pair.slave.isLocked());
    CHECK(diagnosticsOf(pair.slave).isLocked);
    CHECK_FALSE(pair.slave.offset().lockedOffsetNs().has_value());
    pair.run(2);
    CHECK(std::llabs(pair.slave.offset().lockedOffsetNs().value_or(0) - pair.truth()) <= 20);
}

TEST_CASE("A jump of the offset too long for 64 bits is a step, and no drift") {
    // From 8.5e18 ns ahead to 8.5e18 behind, near the latest time a message
    // may carry.
    constexpr uint64_t kFar = 8500000000000000000ULL;
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, announce(kMasterClockId, kClockClassLocked));
    for (uint16_t i = 1; i <= 10; ++i) {
        deliverSyncPair(slave, kMasterClockId, i, i * 1000000000ULL, kFar + i * 1000000000ULL);
    }
    REQUIRE(slave.isLocked());
    REQUIRE(slave.getOffsetNs() == static_cast<int64_t>(kFar));
    for (uint16_t i = 11; i <= 18; ++i) {
        deliverSyncPair(slave, kMasterClockId, i, kFar + i * 1000000000ULL, i * 1000000000ULL);
    }
    CHECK(slave.isLocked());
    CHECK(slave.getOffsetNs() == -static_cast<int64_t>(kFar));
    CHECK(slave.getFrequencyDriftPpb() == doctest::Approx(0.0));
}

TEST_CASE("The parent is known by its newest Announce, better or worse") {
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, announce(kMasterClockId, 6, 128, 128, 0, 0x21));
    REQUIRE(slave.getClockClass() == 6);

    // It loses its reference and says so. Alone, it is still the parent.
    deliverMaster(slave, announce(kMasterClockId, kClockClassFree));
    CHECK(slave.getClockClass() == kClockClassFree);
    CHECK(slave.getClockAccuracy() == kAccuracyUnknown);
    CHECK(diagnosticsOf(slave).clockClass == kClockClassFree);
    const std::string first = slave.getGrandmasterID();

    // It gets it back, and another clock loses to it.
    deliverMaster(slave, announce(kMasterClockId, 6, 128, 128, 0, 0x21));
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK(slave.getGrandmasterID() == first);

    // The next time the other one is already known, and is taken at once.
    deliverMaster(slave, announce(kMasterClockId, kClockClassFree));
    CHECK(slave.getClockClass() == kClockClassLocked);
    CHECK(slave.getGrandmasterID() != first);
}

TEST_CASE("Another grandmaster behind the same parent is another clock") {
    // The relay stays, what it relays changes: nothing measured against the
    // first grandmaster says anything about the second.
    constexpr ClockId kRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, relayedBy(announce(kMasterClockId, kClockClassLocked), kRelay, 1));
    deliverSyncPair(slave, kRelay, 1, 1000000000ULL, 1000008000ULL);
    REQUIRE(slave.getOffsetNs() == 8000);

    deliverMaster(slave, relayedBy(announce(kOtherClockId, kClockClassLocked), kRelay, 1));
    CHECK(slave.getOffsetNs() == 0);
    deliverSyncPair(slave, kRelay, 2, 2000000000ULL, 2000002000ULL);
    CHECK(slave.getOffsetNs() == 2000);
}

TEST_CASE("Stale news of the same grandmaster does not win by its quality") {
    // sec 9.3.4: two paths to one grandmaster are compared by distance. The
    // parent, one step away, relays that the class went from 6 to 248; the
    // path two steps away still says 6.
    constexpr ClockId kNearRelay{0x10, 0, 0, 0xFF, 0xFE, 0, 0, 1};
    constexpr ClockId kFarRelay{0x08, 0, 0, 0xFF, 0xFE, 0, 0, 2};
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, relayedBy(announce(kMasterClockId, 6), kNearRelay, 1));
    deliverMaster(slave, relayedBy(announce(kMasterClockId, 6), kFarRelay, 2));
    deliverMaster(slave, relayedBy(announce(kMasterClockId, kClockClassFree), kNearRelay, 1));
    deliverMaster(slave, relayedBy(announce(kMasterClockId, 6), kFarRelay, 2));
    CHECK(slave.getClockClass() == kClockClassFree);

    // The near relay is the parent still: its Sync counts, the far one's not.
    deliverSyncPair(slave, kFarRelay, 1, 1000000000ULL, 1000009000ULL);
    CHECK(slave.getOffsetNs() == 0);
    deliverSyncPair(slave, kNearRelay, 1, 1000000000ULL, 1000003000ULL);
    CHECK(slave.getOffsetNs() == 3000);

    // Another grandmaster is compared with what the parent says now.
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK(slave.getClockClass() == kClockClassLocked);
}

TEST_CASE("A one-step Sync's correctionField is added to its timestamp") {
    // sec 11.2: offset = t2 - originTimestamp - meanPathDelay - correction.
    PTPSlaveConfig config = slaveConfig();
    config.twoStepOnly = false;

    for (const int64_t correction : {int64_t{1500}, int64_t{-1500}}) {
        CAPTURE(correction);
        PTPSlave slave(config);
        deliverMaster(slave, announce(kMasterClockId, kClockClassLocked));
        Message message = sync(kMasterClockId, 7, -3, /*twoStep=*/false);
        writeTimestamp(message, 1000000000ULL);
        deliverEvent(slave, corrected(message, correction), 1000005000ULL);
        CHECK(slave.getOffsetNs() == 5000 - correction);
    }
}

TEST_CASE("A two-step pair adds both corrections, whatever their sign") {
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, announce(kMasterClockId, kClockClassLocked));
    deliverEvent(slave, corrected(sync(kMasterClockId, 7), -4000), 1000005000ULL);
    deliverGeneral(slave, corrected(followUp(kMasterClockId, 7, 1000000000ULL), 1000));
    CHECK(slave.getOffsetNs() == 5000 + 3000);
}

TEST_CASE("Without a complete Sync of the parent there is no Delay_Req") {
    // Nor is the clock read for one: it is read once, for a request that goes.
    int timesRead = 0;
    const auto now = [&timesRead]() -> uint64_t {
        ++timesRead;
        return 1500000000ULL;
    };
    PTPSlave slave(slaveConfig());
    CHECK_FALSE(slave.beginDelayReq(now).has_value());
    deliverMaster(slave, announce(kMasterClockId, kClockClassFree));
    deliverEvent(slave, sync(kMasterClockId, 1), 1000005000ULL);
    CHECK_FALSE(slave.beginDelayReq(now).has_value());
    CHECK(timesRead == 0);
    deliverGeneral(slave, followUp(kMasterClockId, 1, 1000000000ULL));
    const auto request = slave.beginDelayReq(now);
    REQUIRE(request.has_value());
    CHECK(timesRead == 1);

    // From this port, and with the sequence its answer has to carry.
    CHECK(Message(request->begin(), request->end()) == delayReq(ClockId{}, 1));

    // The Sync of a parent that has been replaced is nobody's.
    deliverMaster(slave, announce(kOtherClockId, kClockClassLocked));
    CHECK_FALSE(slave.beginDelayReq(now).has_value());
}

TEST_CASE("The Delay_Resp's correctionField comes off the path delay") {
    // sec 11.3.2. The request spent `residence` inside a transparent clock,
    // which wrote it in the correctionField: t4 is that much later and the
    // cable is no longer for it. A negative one is a correction as well.
    for (const int64_t residence : {int64_t{400000}, int64_t{-600}}) {
        CAPTURE(residence);
        PTPSlave slave(slaveConfig());
        const uint64_t t3 = askedOver(slave, 1000);
        const uint64_t t4 = t3 + static_cast<uint64_t>(1000 + residence);
        deliverGeneral(slave, corrected(delayResp(kMasterClockId, 1, t4, slave.getPortIdentity()),
                                        residence));
        CHECK(slave.getMeanPathDelayNs() == 1000);
    }
}

TEST_CASE("The delay is the mean of the two ways, however far the master is") {
    // One way 3000, the other -1000: a master 2000 behind, over 1000.
    PTPSlave slave(slaveConfig());
    const uint64_t t3 = askedOver(slave, 3000);
    deliverGeneral(slave, delayResp(kMasterClockId, 1, t3 - 1000, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 1000);

    // A master centuries behind is as good.
    constexpr uint64_t kCenturies = 6000000000000000000ULL;
    PTPSlave far(slaveConfig());
    deliverMaster(far, announce(kMasterClockId, kClockClassFree));
    deliverSyncPair(far, kMasterClockId, 1, 1000000000ULL, 1000000000ULL + kCenturies);
    REQUIRE(far.beginDelayReq([] { return 2000000000ULL + kCenturies; }).has_value());
    deliverGeneral(far, delayResp(kMasterClockId, 1, 2000002000ULL, far.getPortIdentity()));
    CHECK(far.getMeanPathDelayNs() == 1000);

    // But a delay of centuries is none: a clock was set in the middle. Each way
    // fits in 64 bits here and their sum does not.
    REQUIRE(far.beginDelayReq([] { return 2000000000ULL; }).has_value());
    deliverGeneral(far, delayResp(kMasterClockId, 2, 2000000000ULL + kCenturies,
                                  far.getPortIdentity()));
    CHECK(far.getMeanPathDelayNs() == 1000);
}

TEST_CASE("A delay with a step in it is not kept") {
    // The first exchange there is, with the clock set by 37 s between the Sync
    // and the request: 18.5 s of delay, and nothing to compare it with.
    Pair pair(0);
    pair.sync();
    pair.ahead = -37 * kSecond;
    pair.delay();
    CHECK(pair.slave.getMeanPathDelayNs() == 0);
    for (int i = 0; i < 9; ++i) pair.sync();
    REQUIRE(pair.slave.isLocked());
    CHECK(pair.slave.getOffsetNs() == pair.ahead + pair.path);
    pair.delay();
    CHECK(pair.slave.getMeanPathDelayNs() == pair.path);

    // A second is the longest there is.
    for (const int64_t way : {kSecond, kSecond + 1}) {
        CAPTURE(way);
        PTPSlave slave(slaveConfig());
        const uint64_t t3 = askedOver(slave, static_cast<uint64_t>(way));
        deliverGeneral(slave, delayResp(kMasterClockId, 1, t3 + static_cast<uint64_t>(way),
                                        slave.getPortIdentity()));
        CHECK(slave.getMeanPathDelayNs() == (way == kSecond ? kSecond : 0));
    }
}

TEST_CASE("Every Sync is reported, and so is the lock that one takes away") {
    // Two centuries of offset, and an answer that makes as much of the delay.
    // Then the master jumps to near the last time a message may carry, from
    // which that delay could not have been taken in 64 bits.
    constexpr uint64_t kCenturies = 6000000000000000000ULL;
    constexpr uint64_t kLast = 8500000000000000000ULL;
    constexpr uint64_t kEvery = 1000000000ULL;
    PTPSlave slave(slaveConfig());
    std::vector<PTPMeasurement> taken;
    slave.setMeasurementCallback([&](const PTPMeasurement& m) { taken.push_back(m); });
    deliverMaster(slave, announce(kMasterClockId, kClockClassLocked));
    for (uint16_t i = 1; i <= 8; ++i) {
        deliverSyncPair(slave, kMasterClockId, i, i * kEvery, kCenturies + i * kEvery);
    }
    REQUIRE(slave.beginDelayReq([] { return kEvery; }).has_value());
    deliverGeneral(slave, delayResp(kMasterClockId, 1, kCenturies + kEvery,
                                    slave.getPortIdentity()));
    REQUIRE(taken.back().locked);

    for (uint16_t i = 9; i <= 11; ++i) {
        deliverSyncPair(slave, kMasterClockId, i, kLast + i * kEvery, i * kEvery);
    }
    CHECK_FALSE(slave.isLocked());
    REQUIRE(taken.size() == 11);
    CHECK_FALSE(taken.back().locked);
    CHECK(taken.back().offsetFromMasterNs == -static_cast<int64_t>(kLast));
}

TEST_CASE("The delay is measured once per answer and the offset follows every Sync") {
    PTPSlave slave(slaveConfig());
    const uint64_t t3 = askedOver(slave, 1000);
    const Message answer = delayResp(kMasterClockId, 1, t3 + 1000, slave.getPortIdentity());
    deliverGeneral(slave, answer);
    REQUIRE(slave.getMeanPathDelayNs() == 1000);

    // The master moves by 500, and nothing has been asked since. Eight Syncs,
    // which is all the filter remembers.
    for (uint16_t i = 2; i < 10; ++i) {
        const uint64_t t1 = i * 1000000000ULL;
        deliverSyncPair(slave, kMasterClockId, i, t1, t1 + 1500);
    }
    CHECK(slave.getOffsetNs() == 500);
    CHECK(slave.getMeanPathDelayNs() == 1000);

    // The same answer again, with another time in it, answers nothing.
    deliverGeneral(slave, delayResp(kMasterClockId, 1, t3 + 9000, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 1000);
}

TEST_CASE("The answer is measured with the Sync before the request") {
    // sec 11.3.2. One that arrives between the request and its answer, from a
    // master that has moved, does not enter the delay.
    PTPSlave slave(slaveConfig());
    const uint64_t t3 = askedOver(slave, 1000);
    deliverSyncPair(slave, kMasterClockId, 2, 9000000000ULL, 9000007000ULL);
    deliverGeneral(slave, delayResp(kMasterClockId, 1, t3 + 1000, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 1000);
}

TEST_CASE("Only the parent's Delay_Resp is an answer") {
    // The Delay_Req is multicast: another master hears it too and answers
    // with the same sequence and the same requester.
    PTPSlave slave(slaveConfig());
    const uint64_t t3 = askedOver(slave, 1000);
    deliverGeneral(slave, delayResp(kOtherClockId, 1, t3 + 900000, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 0);

    // Nor is one that is wrong about its own length or time, or that answers
    // another request or another port.
    const Message good = delayResp(kMasterClockId, 1, t3 + 1000, slave.getPortIdentity());
    deliverGeneral(slave, withLength(good, 53));
    deliverGeneral(slave, withLength(good, 55));
    deliverGeneral(slave, withNanoseconds(good, 1000000000U));
    deliverGeneral(slave, delayResp(kMasterClockId, 2, t3 + 1000, slave.getPortIdentity()));
    PTPPortIdentity another = slave.getPortIdentity();
    ++another.portNumber;
    deliverGeneral(slave, delayResp(kMasterClockId, 1, t3 + 1000, another));
    CHECK(slave.getMeanPathDelayNs() == 0);

    // None of them used up the request.
    deliverGeneral(slave, good);
    CHECK(slave.getMeanPathDelayNs() == 1000);
}

TEST_CASE("A Pdelay_Req is whole before it leaves, and each answer has its own t1") {
    PTPSlaveConfig config = slaveConfig();
    config.delayMechanism = DelayMechanism::PeerToPeer;
    PTPSlave slave(config);

    // The neighbour's one-step answer: its turnaround is in the correction.
    const auto answerTo = [&](const PTPSlave::PdelayReqMessage& request) {
        const auto sequence = static_cast<uint16_t>((request[30] << 8) | request[31]);
        Message answer = commonHeader(3, 54, 5, sequence, kOtherClockId);
        writeTimestamp(answer, 1000000000ULL);
        const PTPPortIdentity self = slave.getPortIdentity();
        for (size_t i = 0; i < 8; ++i) answer[44 + i] = self.clockIdentity.id[i];
        answer[53] = static_cast<uint8_t>(self.portNumber);
        return answer;
    };

    int timesRead = 0;
    uint64_t t1 = 5000000000ULL;
    const auto now = [&]() -> uint64_t {
        ++timesRead;
        return t1;
    };
    const auto first = slave.beginPdelayReq(now);
    CHECK(timesRead == 1);
    CHECK((first[0] & 0x0F) == 2);
    CHECK(first[3] == 54);
    CHECK(first[33] == 0x7F);  // logMessageInterval, Table 24

    // The answer is there at once. A link of 700 ns.
    deliverEvent(slave, answerTo(first), t1 + 1400);
    CHECK(slave.getMeanPathDelayNs() == 700);

    // The second is asked a second later, and is 300: with the first one's t1
    // it would be half a second. The first one's answer is nobody's by now.
    t1 += 1000000000ULL;
    const auto second = slave.beginPdelayReq(now);
    CHECK(second[31] == first[31] + 1);
    deliverEvent(slave, answerTo(first), t1 + 200);
    CHECK(slave.getMeanPathDelayNs() == 700);
    deliverEvent(slave, answerTo(second), t1 + 600);
    CHECK(slave.getMeanPathDelayNs() == 300);
    CHECK(slave.getPdelayRespCount() == 2);
}

TEST_CASE("The Pdelay_Resp_Follow_Up is taken from whoever sent the Pdelay_Resp") {
    PTPSlaveConfig config = slaveConfig();
    config.delayMechanism = DelayMechanism::PeerToPeer;
    PTPSlave slave(config);
    constexpr uint64_t kT1 = 5000000000ULL;
    const auto request = slave.beginPdelayReq([] { return kT1; });
    const auto sequence = static_cast<uint16_t>((request[30] << 8) | request[31]);

    // The two answers to it, from one clock, with the time of each: the
    // neighbour's receipt of the request and its sending of the answer.
    const auto answer = [&](uint8_t type, const ClockId& from, uint64_t time) {
        Message message = commonHeader(type, 54, 5, sequence, from);
        if (type == 3) message[6] = 2;  // two-step
        writeTimestamp(message, time);
        const PTPPortIdentity self = slave.getPortIdentity();
        for (size_t i = 0; i < 8; ++i) message[44 + i] = self.clockIdentity.id[i];
        message[53] = static_cast<uint8_t>(self.portNumber);
        return message;
    };
    // A link of 700 ns and a turnaround of 1000.
    deliverEvent(slave, answer(3, kOtherClockId, 9000000000ULL), kT1 + 2400);
    deliverGeneral(slave, answer(10, kMasterClockId, 9000000400ULL));
    CHECK(slave.getMeanPathDelayNs() == 0);
    deliverGeneral(slave, fromPort(answer(10, kOtherClockId, 9000000400ULL), 2));
    CHECK(slave.getMeanPathDelayNs() == 0);
    // Neither used up the wait for the right one.
    deliverGeneral(slave, answer(10, kOtherClockId, 9000001000ULL));
    CHECK(slave.getMeanPathDelayNs() == 700);
}

TEST_CASE("What this port sent itself is not a master's") {
    // sec 9.3.2.5. The driver's own master stops when it gives the segment up,
    // and what it sent just before is still to be read.
    PTPSlave slave(slaveConfig());
    const PTPPortIdentity self = slave.getPortIdentity();
    const auto itsPort = static_cast<uint8_t>(self.portNumber);
    ClockId own{};
    for (size_t i = 0; i < own.size(); ++i) own[i] = self.clockIdentity.id[i];

    deliverMaster(slave, fromPort(announce(own, 6), itsPort));
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
    CHECK(diagnosticsOf(slave).announceMessagesReceived == 0);
    deliverSyncPair(slave, own, 1, 1000000000ULL, 1000005000ULL, itsPort);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 0);

    // Another port of the same clock is another sender: two programs of one
    // machine take their identity from the same interface.
    const auto another = static_cast<uint8_t>(itsPort + 1);
    deliverMaster(slave, fromPort(announce(own, 6), another));
    CHECK(diagnosticsOf(slave).isConnected);
    deliverSyncPair(slave, own, 1, 1000000000ULL, 1000005000ULL, another);
    CHECK(slave.getOffsetNs() == 5000);
}

TEST_CASE("A message that is wrong about its length or its time is dropped") {
    const Message goodAnnounce = announce(kMasterClockId, kClockClassLocked);
    const Message goodSync = sync(kMasterClockId, 7);
    const Message goodFollowUp = followUp(kMasterClockId, 7, 1000000000ULL);

    // sec 13.3.2.4: below the type's own length, and above what arrived.
    // sec 5.3.3: nanoseconds is always less than 10^9.
    const auto spoilt = [](const Message& good) {
        return std::vector<Message>{
            withLength(good, good.size() - 1), withLength(good, 0),
            withLength(good, good.size() + 1), withNanoseconds(good, 1000000000U),
            withNanoseconds(good, 0xFFFFFFFFU)};
    };

    PTPSlave slave(slaveConfig());
    for (const auto& bad : spoilt(goodAnnounce)) deliverGeneral(slave, bad);
    CHECK_FALSE(diagnosticsOf(slave).isConnected);
    // Dropped, and counted: otherwise they look like a segment with nobody.
    CHECK(slave.getMalformedCount() == 5);
    deliverMaster(slave, padded(goodAnnounce));
    REQUIRE(diagnosticsOf(slave).isConnected);

    for (const auto& bad : spoilt(goodSync)) deliverEvent(slave, bad, 1000005000ULL);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 0);
    deliverEvent(slave, padded(goodSync), 1000005000ULL);
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 1);

    for (const auto& bad : spoilt(goodFollowUp)) deliverGeneral(slave, bad);
    CHECK(diagnosticsOf(slave).followUpMessagesReceived == 0);
    CHECK(slave.getOffsetNs() == 0);
    deliverGeneral(slave, padded(goodFollowUp));
    CHECK(slave.getOffsetNs() == 5000);
    CHECK(slave.getMalformedCount() == 15);

    // A Management message is nothing this slave reads, and nothing wrong. Nor
    // is version 1 of the protocol, nor what happens in another domain.
    deliverGeneral(slave, commonHeader(0x0D, 48, 4, 1, kMasterClockId));
    deliverEvent(slave, version1Sync(), 1000005000ULL);
    deliverEvent(slave, inDomain(version1Sync(), 0), 1000005000ULL);
    deliverGeneral(slave, inDomain(withLength(goodAnnounce, 63), 9));
    CHECK(slave.getMalformedCount() == 15);
    CHECK(diagnosticsOf(slave).malformedMessageErrors == 15);
}

TEST_CASE("The offset of a master counting from zero fits in its average") {
    // 1.7e18 ns apart, which is where a clock that never learnt the date and
    // this machine are. Eight of those overflow 64 bits.
    PTPSlave slave(slaveConfig());
    deliverMaster(slave, announce(kMasterClockId, kClockClassFree));
    const uint64_t apart = 1700000000000000000ULL;
    for (uint16_t i = 1; i <= 8; ++i) {
        deliverSyncPair(slave, kMasterClockId, i, i * 1000000000ULL, i * 1000000000ULL + apart);
    }
    CHECK(slave.getOffsetNs() == static_cast<int64_t>(apart));
}

TEST_CASE("Each message is only taken on the port that carries it") {
    // IEEE 1588-2008 Table 15: Sync is an event message and Announce a
    // general one. A Sync arriving on 320 has no usable timestamp behind it,
    // and an Announce on 319 is not this profile's traffic.
    PTPSlave slave(slaveConfig());
    deliverEvent(slave, announce(kMasterClockId, kClockClassLocked), 1000000000ULL);
    CHECK_FALSE(diagnosticsOf(slave).isConnected);

    deliverGeneral(slave, sync(kMasterClockId, 7));
    CHECK(diagnosticsOf(slave).syncMessagesReceived == 0);
}
