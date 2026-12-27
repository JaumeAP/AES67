//
// TestPTPDelayExchange.cpp
// AES67 macOS Driver
//
// The half of IEEE 1588-2008 that needs a socket: what this slave makes of a
// Delay_Resp, which it only accepts for a Delay_Req it really sent, and what
// this master puts in one.
//
// TestPTPLoopback runs our master against our slave, so a mistake both share
// passes there, and both clocks being the same one its delay is noise. Here
// the other end is this file: it writes the messages, so the path between the
// two is whatever a case says it is -- 100 ms, a hundred times what the
// scheduler can add, which is why no case here depends on the machine being
// quiet.
//
// lo0 and high ports, one pair per case, so nothing meets anything.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "support/PtpMessages.h"

#include "NetworkEngine/PTP/PTPClockSource.h"
#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPMaster.h"
#include "NetworkEngine/PTP/PTPSlave.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <thread>

using namespace AES67;
using namespace AES67::Testing;

namespace {

constexpr int64_t kMs = 1000000;
constexpr int64_t kPathNs = 100 * kMs;
constexpr int64_t kNoiseNs = 25 * kMs;

constexpr ClockId kParent{0x02, 0, 0, 0, 0, 0, 0, 1};
constexpr ClockId kStranger{0x02, 0, 0, 0, 0, 0, 0, 2};
constexpr ClockId kGrandmaster{0x02, 0, 0, 0, 0, 0, 0, 9};

/// This machine's clock, as the nanoseconds a message carries.
uint64_t systemNs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::system_clock::now().time_since_epoch())
                                     .count());
}

template <typename Predicate>
bool waitFor(Predicate&& done, int milliseconds) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < deadline) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return done();
}

/// Hands the slave the parent's Announce every 20 ms for a while.
void keepAnnouncing(PTPSlave& slave, int milliseconds) {
    waitFor(
        [&] {
            deliverGeneral(slave, announce(kParent, 6));
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return false;
        },
        milliseconds);
}

int delayReqsSent(const PTPSlave& slave) {
    PTPDiagnostics diag;
    slave.updateDiagnostics(diag);
    return static_cast<int>(diag.delayReqMessagesSent);
}

PTPSlaveConfig slaveOn(uint16_t port) {
    PTPSlaveConfig config;
    config.interfaceName = "lo0";
    config.eventPort = port;
    config.generalPort = static_cast<uint16_t>(port + 1);
    // Long enough for a case to answer the first request before the second.
    config.delayReqIntervalMs = 400;
    config.followAdvertisedIntervals = false;
    return config;
}

/// Follows kParent over a path of kPathNs, up to the moment its first
/// Delay_Req (sequence 1) has gone out. Returns when that was, to a
/// millisecond or so.
uint64_t untilFirstDelayReq(PTPSlave& slave) {
    deliverMaster(slave, announce(kParent, 6));
    const uint64_t t1 = systemNs();
    deliverSyncPair(slave, kParent, 1, t1, t1 + kPathNs);
    REQUIRE(waitFor([&] { return delayReqsSent(slave) >= 1; }, 5000));
    return systemNs();
}

/// A station of the segment that is neither our master nor our slave.
class Station {
public:
    explicit Station(uint16_t eventPort)
        : eventPort_(eventPort), socket_(::socket(AF_INET, SOCK_DGRAM, 0)) {
        REQUIRE(socket_ >= 0);
        const int on = 1;
        ::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        ::setsockopt(socket_, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
        struct timeval wait {0, 100000};
        ::setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));

        // Bound to the general port: a Delay_Resp is what it listens for.
        struct sockaddr_in local {};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        local.sin_port = htons(static_cast<uint16_t>(eventPort + 1));
        REQUIRE(::bind(socket_, reinterpret_cast<struct sockaddr*>(&local), sizeof(local)) == 0);

        struct ip_mreq join {};
        join.imr_multiaddr.s_addr = ::inet_addr("224.0.1.129");
        join.imr_interface.s_addr = ::inet_addr("127.0.0.1");
        REQUIRE(::setsockopt(socket_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &join, sizeof(join)) == 0);
        ::setsockopt(socket_, IPPROTO_IP, IP_MULTICAST_IF, &join.imr_interface,
                     sizeof(join.imr_interface));
    }
    ~Station() { ::close(socket_); }
    Station(const Station&) = delete;
    Station& operator=(const Station&) = delete;

    void send(const Message& m, bool event) {
        struct sockaddr_in to {};
        to.sin_family = AF_INET;
        to.sin_addr.s_addr = ::inet_addr("224.0.1.129");
        to.sin_port = htons(static_cast<uint16_t>(event ? eventPort_ : eventPort_ + 1));
        REQUIRE(::sendto(socket_, m.data(), m.size(), 0,
                         reinterpret_cast<struct sockaddr*>(&to), sizeof(to)) ==
                static_cast<ssize_t>(m.size()));
    }

    /// The next Delay_Resp on the segment, or nothing within the time given.
    Message nextDelayResp(int milliseconds) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
        uint8_t buffer[1500];
        while (std::chrono::steady_clock::now() < deadline) {
            const ssize_t n = ::recv(socket_, buffer, sizeof(buffer), 0);
            if (n >= 54 && (buffer[0] & 0x0F) == 0x09) return Message(buffer, buffer + n);
        }
        return {};
    }

private:
    uint16_t eventPort_;
    int socket_;
};

PTPMasterConfig masterOn(uint16_t port) {
    PTPMasterConfig config;
    config.interfaceName = "lo0";
    config.eventPort = port;
    config.generalPort = static_cast<uint16_t>(port + 1);
    config.logAnnounceInterval = -3;  // 125 ms: a receipt timeout of 375 ms
    return config;
}

}  // namespace

TEST_CASE("The Delay_Resp's correctionField comes off the path delay") {
    // sec 11.3.2. The request spent `residence` inside a transparent clock,
    // which wrote it in the correctionField: t4 is that much later and the
    // cable is no longer for it. A negative one is a correction as well.
    uint16_t port = 10431;
    for (const int64_t residence : {400 * kMs, -60 * kMs}) {
        CAPTURE(residence);
        PTPSlave slave(slaveOn(port));
        port = static_cast<uint16_t>(port + 2);
        REQUIRE(slave.start());
        const uint64_t t3 = untilFirstDelayReq(slave);
        const uint64_t t4 = t3 + static_cast<uint64_t>(kPathNs + residence);
        deliverGeneral(slave,
                       corrected(delayResp(kParent, 1, t4, slave.getPortIdentity()), residence));

        const int64_t delay = slave.getMeanPathDelayNs();
        CAPTURE(delay);
        CHECK(std::llabs(delay - kPathNs) < kNoiseNs);
        slave.stop();
    }
}

TEST_CASE("The delay is measured once per answer and the offset follows every Sync") {
    PTPSlave slave(slaveOn(10441));
    REQUIRE(slave.start());
    const uint64_t t3 = untilFirstDelayReq(slave);
    deliverGeneral(slave, delayResp(kParent, 1, t3 + kPathNs, slave.getPortIdentity()));
    const int64_t delay = slave.getMeanPathDelayNs();
    REQUIRE(std::llabs(delay - kPathNs) < kNoiseNs);

    // The master moves by a millisecond, and nothing has been asked since.
    // Eight Syncs, which is all the offset filter remembers.
    const uint64_t t1 = systemNs();
    for (uint16_t i = 0; i < 8; ++i) {
        const uint64_t at = t1 + i * 125ULL * kMs;
        deliverSyncPair(slave, kParent, static_cast<uint16_t>(2 + i), at,
                        at + static_cast<uint64_t>(delay + kMs));
    }
    CHECK(slave.getOffsetNs() == kMs);
    CHECK(slave.getMeanPathDelayNs() == delay);
    slave.stop();
}

TEST_CASE("Only the parent's Delay_Resp is an answer") {
    // The Delay_Req is multicast: another master hears it too and answers
    // with the same sequence and the same requester.
    PTPSlave slave(slaveOn(10443));
    REQUIRE(slave.start());
    const uint64_t t3 = untilFirstDelayReq(slave);
    deliverGeneral(slave, delayResp(kStranger, 1, t3 + 900 * kMs, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 0);

    // Nor is one that is wrong about its own length or time.
    const Message good = delayResp(kParent, 1, t3 + kPathNs, slave.getPortIdentity());
    deliverGeneral(slave, withLength(good, 53));
    deliverGeneral(slave, withLength(good, 55));
    deliverGeneral(slave, withNanoseconds(good, 1000000000U));
    CHECK(slave.getMeanPathDelayNs() == 0);

    // None of them used up the request.
    deliverGeneral(slave, good);
    CHECK(std::llabs(slave.getMeanPathDelayNs() - kPathNs) < kNoiseNs);
    slave.stop();
}

TEST_CASE("Another path to the same grandmaster does not keep a silent parent") {
    // Both relay one grandmaster. The parent speaks and stops; the other,
    // three steps away, goes on, and only the parent's own Announce renews the
    // parent's timeout (sec 9.2.6.11).
    const Message near =
        relayedBy(announce(kGrandmaster, 6, 128, 128, 0, 0x21), kParent, 1);
    const Message far =
        relayedBy(announce(kGrandmaster, 6, 128, 128, 0, 0x31), kStranger, 3);
    PTPSlaveConfig config = slaveOn(10445);
    config.announceIntervalMs = 100;  // three of them: 300 ms
    PTPSlave slave(config);
    Station station(config.eventPort);
    REQUIRE(slave.start());

    deliverMaster(slave, near);
    deliverMaster(slave, far);
    CHECK(slave.getClockAccuracy() == 0x21);

    // What says the parent was given up is that the other one is taken.
    const bool taken = waitFor(
        [&] {
            station.send(far, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            return slave.getClockAccuracy() == 0x31;
        },
        3000);
    CHECK(taken);
    slave.stop();
}

TEST_CASE("A parent that goes silent is lost with nothing else on the segment") {
    // sec 9.2.6.11. Not one datagram reaches the sockets here: the Announce
    // is handed in, and the timeout has to run on silence alone.
    PTPSlaveConfig config = slaveOn(10453);
    config.announceIntervalMs = 100;  // three of them: 300 ms
    PTPSlave slave(config);
    std::atomic<int> endings{0};
    slave.setMeasurementCallback([&](const PTPMeasurement& m) {
        if (!m.valid) ++endings;
    });
    REQUIRE(slave.start());

    // While it announces it is kept, well past the timeout.
    const auto speaksUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(900);
    while (std::chrono::steady_clock::now() < speaksUntil) {
        deliverMaster(slave, announce(kParent, 6));
        CHECK_FALSE(slave.getGrandmasterID().empty());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    CHECK(endings == 0);
    CHECK(waitFor([&] { return slave.getGrandmasterID().empty(); }, 3000));
    // Whoever takes the measurements hears of it, and again on stopping.
    CHECK(waitFor([&] { return endings == 1; }, 1000));
    slave.stop();
    CHECK(endings == 2);
}

TEST_CASE("The same parent back after a timeout starts from nothing") {
    PTPSlaveConfig config = slaveOn(10455);
    config.announceIntervalMs = 200;  // three of them: 600 ms
    PTPSlave slave(config);
    REQUIRE(slave.start());

    // A delay, an offset and a drift, which takes two Syncs half a second
    // apart, all different from zero.
    const uint64_t t3 = untilFirstDelayReq(slave);
    deliverGeneral(slave, delayResp(kParent, 1, t3 + kPathNs, slave.getPortIdentity()));
    keepAnnouncing(slave, 700);
    uint64_t t1 = systemNs();
    deliverSyncPair(slave, kParent, 2, t1, t1 + 3 * kPathNs);
    REQUIRE(slave.getMeanPathDelayNs() != 0);
    REQUIRE(slave.getOffsetNs() != 0);
    REQUIRE(slave.getFrequencyDriftPpb() > 0.0);

    // Lost, and nothing of it is reported any more.
    REQUIRE(waitFor([&] { return slave.getGrandmasterID().empty(); }, 3000));
    CHECK(slave.getMeanPathDelayNs() == 0);
    CHECK(slave.getOffsetNs() == 0);
    CHECK(std::abs(slave.getFrequencyDriftPpb()) < 1e-9);

    // Back, and no Delay_Req goes out until it has sent a whole Sync: the
    // last one of before is not a Sync to measure with.
    const int sent = delayReqsSent(slave);
    keepAnnouncing(slave, 1000);
    CHECK(delayReqsSent(slave) == sent);

    t1 = systemNs();
    deliverSyncPair(slave, kParent, 3, t1, t1 + kPathNs);
    CHECK(slave.getOffsetNs() == kPathNs);
    CHECK(std::abs(slave.getFrequencyDriftPpb()) < 1e-9);
    CHECK(waitFor([&] {
        deliverGeneral(slave, announce(kParent, 6));
        return delayReqsSent(slave) > sent;
    }, 3000));
    slave.stop();
}

TEST_CASE("A new parent does not wait out the last one's Delay_Req interval") {
    PTPSlaveConfig config = slaveOn(10457);
    config.followAdvertisedIntervals = true;
    PTPSlave slave(config);
    REQUIRE(slave.start());

    // The parent asks for a Delay_Req every 32 s.
    const uint64_t t3 = untilFirstDelayReq(slave);
    deliverGeneral(slave, delayResp(kParent, 1, t3 + kPathNs, slave.getPortIdentity(), 5));
    REQUIRE(slave.getAdvertisedDelayReqIntervalMs() == 32000);
    // Long enough for the wait to be the 32 s one whichever way it is timed.
    keepAnnouncing(slave, 1000);
    const int sent = delayReqsSent(slave);

    // A better one takes over and asks for nothing yet.
    deliverMaster(slave, announce(kStranger, 6, 10));
    const uint64_t t1 = systemNs();
    deliverSyncPair(slave, kStranger, 1, t1, t1 + kPathNs);
    CHECK(waitFor([&] { return delayReqsSent(slave) > sent; }, 2000));
    slave.stop();
}

TEST_CASE("The master returns the request's correctionField") {
    const uint16_t port = 10447;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());
    REQUIRE(waitFor([&] { return master.isActive(); }, 5000));

    // First the ones that must not be answered at all.
    const Message bad = delayReq(kStranger, 40);
    station.send(withLength(bad, 43), true);
    station.send(withLength(bad, 45), true);
    station.send(withNanoseconds(bad, 0xFF000000U), true);

    // Then a good one, padded: octets after messageLength are legal. -2.5 ns.
    Message request = delayReq(kStranger, 41);
    for (size_t i = 8; i < 13; ++i) request[i] = 0xFF;
    request[13] = 0xFD;
    request[14] = 0x80;
    station.send(padded(request), true);

    const Message response = station.nextDelayResp(5000);
    REQUIRE(response.size() == 54);
    CHECK(response[31] == 41);
    CHECK(response[51] == kStranger[7]);
    CHECK(Message(response.begin() + 8, response.begin() + 16) ==
          Message(request.begin() + 8, request.begin() + 16));
    master.stop();
}

TEST_CASE("The master's competitor is known by its newest Announce") {
    const uint16_t port = 10449;
    PTPMasterConfig config = masterOn(port);
    config.logAnnounceInterval = 0;  // no timeout inside this case
    InternalClockSource clock;
    PTPMaster master(config, clock);
    Station station(port);
    REQUIRE(master.start());

    // One Announce that is not one, first in the queue and so first read.
    station.send(withLength(announce(kParent, 6, 1), 63), false);
    station.send(announce(kParent, 6), false);
    station.send(announce(kParent, 250), false);
    REQUIRE(waitFor([&] { return master.foreignAnnounceCount() >= 2; }, 5000));
    REQUIRE(waitFor([&] { return master.currentCompetitor().has_value(); }, 1000));
    CHECK(master.foreignAnnounceCount() == 2);
    CHECK(master.currentCompetitor()->dataset.priority1 == 128);
    CHECK(master.currentCompetitor()->dataset.clockClass == 250);

    // Worse than our 248 now: this port takes the segment instead of
    // deferring to a clock that no longer exists as remembered.
    CHECK(waitFor([&] { return master.isActive(); }, 5000));
    master.stop();
}

TEST_CASE("One forged Announce does not silence the master, two do") {
    // sec 9.3.2.5. Better than any clock and announcing every 32 s: believed
    // at once, it would keep this port Passive for 96 s.
    const uint16_t port = 10461;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());
    REQUIRE(waitFor([&] { return master.isActive(); }, 5000));

    const Message forged = announce(kStranger, 6, 0, 128, 5);
    station.send(forged, false);
    REQUIRE(waitFor([&] { return master.foreignAnnounceCount() == 1; }, 5000));
    CHECK_FALSE(waitFor([&] { return master.currentCompetitor().has_value(); }, 500));
    CHECK(master.isActive());

    station.send(forged, false);
    CHECK(waitFor([&] { return !master.isActive(); }, 5000));
    master.stop();
}

TEST_CASE("A master that starts again has heard nobody yet") {
    const uint16_t port = 10463;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());
    // Alive for another 96 s by its own interval.
    station.send(announce(kParent, 6, 10, 128, 5), false);
    station.send(announce(kParent, 6, 10, 128, 5), false);
    REQUIRE(waitFor([&] { return master.currentCompetitor().has_value(); }, 5000));

    master.stop();
    REQUIRE(master.start());
    CHECK_FALSE(master.currentCompetitor().has_value());
    CHECK(waitFor([&] { return master.isActive(); }, 5000));
    master.stop();
}

TEST_CASE("A competitor that has left is not kept alive by a worse one") {
    const uint16_t port = 10451;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());

    station.send(announce(kParent, 6, 10, 128, -3), false);
    station.send(announce(kParent, 6, 10, 128, -3), false);
    REQUIRE(waitFor([&] { return master.currentCompetitor().has_value(); }, 5000));
    CHECK(master.currentCompetitor()->dataset.priority1 == 10);

    const bool replaced = waitFor(
        [&] {
            station.send(announce(kStranger, 6, 20, 128, -3), false);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const auto competitor = master.currentCompetitor();
            return competitor.has_value() && competitor->dataset.priority1 == 20;
        },
        4000);
    CHECK(replaced);
    // The other one was better than us all along, so the segment was never
    // ours to take: not one Announce of this port went out.
    CHECK(master.announceSentCount() == 0);
    master.stop();
}

TEST_CASE("A competitor is timed by the interval it announces") {
    // Four of our intervals between two of its messages, and three are our
    // receipt timeout: timed by ours it would come and go with each of them.
    const uint16_t port = 10459;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());

    // One more than its interval calls for, so that it is a master by the
    // time the first check comes.
    station.send(announce(kParent, 6, 10, 128, -1), false);
    for (int i = 0; i < 5; ++i) {
        station.send(announce(kParent, 6, 10, 128, -1), false);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(master.currentCompetitor().has_value());
    }
    CHECK(master.announceSentCount() == 0);

    // And gone, after three of its own, it does not hold the segment.
    CHECK(waitFor([&] { return master.isActive(); }, 5000));
    master.stop();
}
