//
// TestPTPDelayExchange.cpp
// AES67 macOS Driver
//
// The half of IEEE 1588-2008 that needs a socket, a thread or the passing of
// time: the requests a running slave really sends, the masters it gives up,
// and what this driver's own master answers and defers to. What a slave
// computes from the messages needs none of that and is in TestPTPSlave.
//
// TestPTPLoopback runs our master against our slave, so a mistake both share
// passes there, and both clocks being the same one its delay is noise. Here
// the other end is this file: it writes the messages, so the path between the
// two is whatever a case says it is -- 100 ms, a hundred times what the
// scheduler usually adds.
//
// lo0 and high ports, one pair per case, so nothing meets anything.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "support/PtpMessages.h"
#include "support/WaitFor.h"

#include "NetworkEngine/PTP/PTPClockSource.h"
#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPMaster.h"
#include "NetworkEngine/PTP/PTPSlave.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/resource.h>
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

/// The shared one, in the milliseconds this suite counts in.
template <typename Predicate>
bool waitFor(Predicate&& done, int milliseconds) {
    return TestSupport::waitFor(done, std::chrono::milliseconds(milliseconds));
}

/// Hands the slave the parent's Announce every 20 ms for a while.
void keepAnnouncing(PTPSlave& slave, int milliseconds) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
    while (std::chrono::steady_clock::now() < end) {
        deliverGeneral(slave, announce(kParent, 6));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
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
    enum class Hears { General, Event };

    explicit Station(uint16_t eventPort, const char* group = "224.0.1.129",
                     Hears hears = Hears::General)
        : eventPort_(eventPort),
          group_(::inet_addr(group)),
          socket_(::socket(AF_INET, SOCK_DGRAM, 0)) {
        REQUIRE(socket_ >= 0);
        const int on = 1;
        ::setsockopt(socket_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        ::setsockopt(socket_, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
        struct timeval wait {0, 100000};
        ::setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));

        // Bound to one of the two ports: what it listens for is there.
        struct sockaddr_in local {};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_ANY);
        local.sin_port =
            htons(static_cast<uint16_t>(hears == Hears::Event ? eventPort : eventPort + 1));
        REQUIRE(::bind(socket_, reinterpret_cast<struct sockaddr*>(&local), sizeof(local)) == 0);

        struct ip_mreq join {};
        join.imr_multiaddr.s_addr = group_;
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
        to.sin_addr.s_addr = group_;
        to.sin_port = htons(static_cast<uint16_t>(event ? eventPort_ : eventPort_ + 1));
        REQUIRE(::sendto(socket_, m.data(), m.size(), 0,
                         reinterpret_cast<struct sockaddr*>(&to), sizeof(to)) ==
                static_cast<ssize_t>(m.size()));
    }

    /// The next message of that type on the port it hears, or nothing within the
    /// time given.
    Message next(PTPMessageType type, int milliseconds) {
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(milliseconds);
        uint8_t buffer[1500];
        while (std::chrono::steady_clock::now() < deadline) {
            const ssize_t n = ::recv(socket_, buffer, sizeof(buffer), 0);
            if (n >= 34 && (buffer[0] & 0x0F) == static_cast<uint8_t>(type)) {
                return Message(buffer, buffer + n);
            }
        }
        return {};
    }

private:
    uint16_t eventPort_;
    in_addr_t group_;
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

TEST_CASE("The request that goes out is the one whose answer is taken") {
    // Socket and all: a real Delay_Req, and t3 taken from this machine's clock
    // as it leaves. The arithmetic itself is TestPTPSlave's.
    PTPSlave slave(slaveOn(10431));
    REQUIRE(slave.start());
    const uint64_t t3 = untilFirstDelayReq(slave);
    deliverGeneral(slave, delayResp(kParent, 1, t3 + kPathNs, slave.getPortIdentity()));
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

TEST_CASE("A slave that has been stopped has no master") {
    PTPSlave slave(slaveOn(10471));
    REQUIRE(slave.start());
    const uint64_t t3 = untilFirstDelayReq(slave);
    deliverGeneral(slave, delayResp(kParent, 1, t3 + kPathNs, slave.getPortIdentity()));
    const uint64_t t1 = systemNs();
    // The filter has the first one, 100 ms, all of which was path. A little
    // more, and what is over is offset.
    deliverSyncPair(slave, kParent, 2, t1, t1 + kPathNs + 500000);
    REQUIRE(slave.getOffsetNs() != 0);
    REQUIRE(slave.getClockClass() == 6);

    slave.stop();
    CHECK(slave.getGrandmasterID().empty());
    CHECK(slave.getClockClass() == 255);
    CHECK(slave.getClockAccuracy() == 0xFE);
    CHECK(slave.getOffsetNs() == 0);
    CHECK(slave.getMeanPathDelayNs() == 0);
    CHECK_FALSE(slave.isLocked());

    PTPDiagnostics diag;
    slave.updateDiagnostics(diag);
    CHECK_FALSE(diag.isConnected);
    CHECK_FALSE(diag.isLocked);
    CHECK(diag.masterClockID.empty());
    CHECK(diag.clockClass == 255);
    CHECK(diag.clockAccuracy == 0xFE);
    CHECK(diag.offsetNs == 0);
    // What it heard is still history.
    CHECK(diag.syncMessagesReceived == 2);
}

TEST_CASE("The same parent back after a timeout starts from nothing") {
    PTPSlaveConfig config = slaveOn(10455);
    config.announceIntervalMs = 200;  // three of them: 600 ms
    PTPSlave slave(config);
    REQUIRE(slave.start());

    // A delay, an offset and a drift, all different from zero. A drift takes
    // a lock: eight Syncs, 10 us further each time.
    const uint64_t t3 = untilFirstDelayReq(slave);
    deliverGeneral(slave, delayResp(kParent, 1, t3 + kPathNs, slave.getPortIdentity()));
    uint64_t t1 = systemNs();
    for (uint16_t i = 2; i <= 10; ++i) {
        t1 += 125 * kMs;
        deliverSyncPair(slave, kParent, i, t1, t1 + 3 * kPathNs + i * 10000U);
    }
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
    deliverSyncPair(slave, kParent, 11, t1, t1 + kPathNs);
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

    const Message response = station.next(PTPMessageType::Delay_Resp, 5000);
    REQUIRE(response.size() == 54);
    CHECK(response[31] == 41);
    CHECK(response[51] == kStranger[7]);
    CHECK(Message(response.begin() + 8, response.begin() + 16) ==
          Message(request.begin() + 8, request.begin() + 16));
    master.stop();
}

TEST_CASE("The answer to a Pdelay_Req returns its correctionField once") {
    // sec 11.4.3. The requester takes the corrections of both answers off, so
    // it is in the Follow_Up and the Pdelay_Resp has none.
    PTPSlaveConfig config = slaveOn(10479);
    config.delayMechanism = DelayMechanism::PeerToPeer;
    config.multicastLoopback = true;
    PTPSlave slave(config);
    Station event(config.eventPort, "224.0.0.107", Station::Hears::Event);
    Station general(config.eventPort, "224.0.0.107");
    REQUIRE(slave.start());

    // -2.5 ns, to see the sign and the fraction travel.
    Message request = commonHeader(2, 54, 5, 41, kStranger);
    for (size_t i = 8; i < 13; ++i) request[i] = 0xFF;
    request[13] = 0xFD;
    request[14] = 0x80;
    event.send(request, true);

    const Message response = event.next(PTPMessageType::Pdelay_Resp, 5000);
    REQUIRE(response.size() == 54);
    CHECK(response[31] == 41);
    CHECK(Message(response.begin() + 8, response.begin() + 16) == Message(8, 0));
    const Message followUp = general.next(PTPMessageType::Pdelay_Resp_FU, 5000);
    REQUIRE(followUp.size() == 54);
    CHECK(followUp[31] == 41);
    CHECK(followUp[51] == kStranger[7]);
    CHECK(Message(followUp.begin() + 8, followUp.begin() + 16) ==
          Message(request.begin() + 8, request.begin() + 16));
    slave.stop();
}

TEST_CASE("The master neither defers to another profile nor answers it") {
    // majorSdoId 1 is 802.1AS, which has no Delay_Req. One with a 1 there is
    // from version 1 hardware (IEEE 1588-2008 Annex D) and is answered.
    const auto ofProfile = [](Message message, uint8_t majorSdoId) {
        message[0] = static_cast<uint8_t>((message[0] & 0x0F) | (majorSdoId << 4));
        return message;
    };
    const uint16_t port = 10481;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());
    REQUIRE(waitFor([&] { return master.isActive(); }, 5000));

    const Message better = announce(kParent, 6, 1);
    for (int i = 0; i < 3; ++i) station.send(ofProfile(better, 1), false);
    // Nor is what is wrong in it anything of ours to count.
    station.send(ofProfile(withLength(better, 63), 1), false);
    CHECK_FALSE(waitFor([&] { return !master.isActive(); }, 700));
    CHECK(master.foreignAnnounceCount() == 0);
    CHECK(master.malformedCount() == 0);

    station.send(ofProfile(delayReq(kStranger, 50), 2), true);
    station.send(ofProfile(delayReq(kStranger, 51), 1), true);
    station.send(delayReq(kStranger, 52), true);
    for (const uint8_t answered : {51, 52}) {
        const Message response = station.next(PTPMessageType::Delay_Resp, 5000);
        REQUIRE(response.size() == 54);
        CHECK(response[31] == answered);
    }

    // And one of our own profile it defers to.
    for (int i = 0; i < 2; ++i) station.send(better, false);
    CHECK(waitFor([&] { return !master.isActive(); }, 5000));
    master.stop();
}

TEST_CASE("A master whose wait fails for a while hears again afterwards") {
    // Sending is another thread's, so one that stopped listening would hold
    // the segment against a better clock for good.
    const uint16_t port = 10477;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());
    REQUIRE(waitFor([&] { return master.isActive(); }, 5000));

    // poll() refuses more descriptors than the process may open. The ones
    // already open go on working.
    struct rlimit limit {};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit) == 0);
    struct rlimit one = limit;
    one.rlim_cur = 1;
    REQUIRE(::setrlimit(RLIMIT_NOFILE, &one) == 0);
    struct pollfd two[] = {{-1, POLLIN, 0}, {-1, POLLIN, 0}};
    const int refused = ::poll(two, 2, 0);
    // Longer than one wait, so that the next one is refused.
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    REQUIRE(::setrlimit(RLIMIT_NOFILE, &limit) == 0);
    REQUIRE(refused == -1);

    station.send(announce(kParent, 6, 10), false);
    station.send(announce(kParent, 6, 10), false);
    CHECK(waitFor([&] { return !master.isActive(); }, 2000));
    master.stop();
}

TEST_CASE("The master's Follow_Up carries the Sync interval") {
    // IEEE 1588-2008 Table 24.
    const uint16_t port = 10475;
    PTPMasterConfig config = masterOn(port);
    config.logSyncInterval = -4;
    InternalClockSource clock;
    PTPMaster master(config, clock);
    Station station(port);
    REQUIRE(master.start());
    const Message followUp = station.next(PTPMessageType::Follow_Up, 5000);
    REQUIRE(followUp.size() == 44);
    CHECK(static_cast<int8_t>(followUp[33]) == -4);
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

    // What is not ours, first in the queue and so first read: version 1 of the
    // protocol, in a domain that reads as ours too, and somebody else's domain,
    // whatever is wrong there.
    station.send(version1Sync(), false);
    station.send(inDomain(version1Sync(), 0), false);
    station.send(inDomain(withLength(announce(kParent, 6, 1), 63), 9), false);
    // Then one Announce that is not one, which is all that counts as wrong.
    station.send(withLength(announce(kParent, 6, 1), 63), false);
    station.send(announce(kParent, 6), false);
    station.send(announce(kParent, 250), false);
    REQUIRE(waitFor([&] { return master.foreignAnnounceCount() >= 2; }, 5000));
    REQUIRE(waitFor([&] { return master.currentCompetitor().has_value(); }, 1000));
    CHECK(master.foreignAnnounceCount() == 2);
    CHECK(master.malformedCount() == 1);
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

TEST_CASE("A listening port waits for the second Announce of a better clock") {
    // It listens for 3 s. The other clock is heard at 1.5 s and every 2 s from
    // there, so its second Announce comes half a second after that.
    const uint16_t port = 10465;
    PTPMasterConfig config = masterOn(port);
    config.logAnnounceInterval = 0;
    InternalClockSource clock;
    PTPMaster master(config, clock);
    Station station(port);
    REQUIRE(master.start());

    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    for (int i = 0; i < 2; ++i) {
        station.send(announce(kParent, 6, 10, 128, 1), false);
        CHECK_FALSE(waitFor([&] { return master.isActive(); }, 2000));
    }
    CHECK(master.currentCompetitor().has_value());
    CHECK(master.announceSentCount() == 0);
    CHECK(master.syncSentCount() == 0);
    master.stop();
}

TEST_CASE("Forged Announces hold a listening port for 3 s and no longer") {
    // Its own window is 375 ms.
    InternalClockSource clock;
    PTPMaster one(masterOn(10467), clock);
    PTPMaster many(masterOn(10469), clock);
    Station toOne(10467);
    Station toMany(10469);
    REQUIRE(one.start());
    REQUIRE(many.start());
    const auto start = std::chrono::steady_clock::now();

    // Once, by a clock that claims to announce every 32 s; and by a new clock
    // each time, which always leaves one that has been heard only once.
    toOne.send(announce(kStranger, 6, 0, 128, 5), false);
    ClockId invented{0x02, 0, 0, 0, 0, 0, 0, 0};
    CHECK(waitFor(
        [&] {
            ++invented[6];
            toMany.send(announce(invented, 6, 0, 128, 5), false);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            return one.isActive() && many.isActive();
        },
        6000));
    // It was waited for, too: the forged one cannot be told from a real one.
    CHECK(std::chrono::steady_clock::now() - start > std::chrono::seconds(3));
    one.stop();
    many.stop();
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
    CHECK_FALSE(master.currentCompetitor().has_value());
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

TEST_CASE("What the master hears of another one is not late, however long it has listened") {
    // A master's own traffic: 8 Sync against 8 Follow_Up and an Announce, so
    // the general port carries nine messages for every eight of the event one.
    // Two seconds of it here are as many as four minutes at the usual rate.
    const uint16_t port = 10473;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());

    const Message competitor = announce(kParent, 6, 10);
    uint16_t sequence = 0;
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (std::chrono::steady_clock::now() < end) {
        ++sequence;
        station.send(sync(kParent, sequence), true);
        station.send(followUp(kParent, sequence, 1000000000ULL), false);
        if (sequence % 8 == 0) station.send(competitor, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(sequence > 500);
    REQUIRE(master.currentCompetitor().has_value());

    // A better one arrives: known at its second Announce.
    station.send(announce(kStranger, 6, 5), false);
    station.send(announce(kStranger, 6, 5), false);
    CHECK(waitFor(
        [&] {
            const auto best = master.currentCompetitor();
            return best.has_value() && best->dataset.priority1 == 5;
        },
        300));

    // And both go silent: three of their intervals of a second, and one look
    // at the segment every 200 ms.
    CHECK(waitFor([&] { return master.isActive(); }, 4500));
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

    station.send(announce(kParent, 6, 10, 128, -1), false);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    station.send(announce(kParent, 6, 10, 128, -1), false);
    REQUIRE(waitFor([&] { return master.currentCompetitor().has_value(); }, 1000));
    for (int i = 0; i < 4; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        CHECK(master.currentCompetitor().has_value());
        station.send(announce(kParent, 6, 10, 128, -1), false);
    }
    CHECK(master.announceSentCount() == 0);

    // And gone, after three of its own, it does not hold the segment.
    CHECK(waitFor([&] { return master.isActive(); }, 5000));
    master.stop();
}
