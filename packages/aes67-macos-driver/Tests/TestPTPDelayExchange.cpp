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

#include "NetworkEngine/PTP/PTPClockSource.h"
#include "NetworkEngine/PTP/PTPDiagnostics.h"
#include "NetworkEngine/PTP/PTPMaster.h"
#include "NetworkEngine/PTP/PTPSlave.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace AES67;

namespace {

constexpr int64_t kMs = 1000000;
constexpr int64_t kPathNs = 100 * kMs;
constexpr int64_t kNoiseNs = 25 * kMs;

/// The last octet of a clock identity tells the clocks of this file apart.
constexpr uint8_t kParent = 0x01;
constexpr uint8_t kStranger = 0x02;

using Message = std::vector<uint8_t>;

Message header(PTPMessageType type, size_t size, uint8_t clock, uint16_t sequenceId) {
    Message m(size, 0);
    m[0] = static_cast<uint8_t>(type);
    m[1] = 2;
    m[3] = static_cast<uint8_t>(size);
    m[20] = 0x02;
    m[27] = clock;
    m[29] = 1;
    m[30] = static_cast<uint8_t>(sequenceId >> 8);
    m[31] = static_cast<uint8_t>(sequenceId & 0xFF);
    return m;
}

void putTime(Message& m, int64_t nanoseconds) {
    const uint64_t seconds = static_cast<uint64_t>(nanoseconds) / 1000000000ULL;
    const uint64_t rest = static_cast<uint64_t>(nanoseconds) % 1000000000ULL;
    for (size_t i = 0; i < 6; ++i) m[39 - i] = static_cast<uint8_t>((seconds >> (8 * i)) & 0xFF);
    for (size_t i = 0; i < 4; ++i) m[43 - i] = static_cast<uint8_t>((rest >> (8 * i)) & 0xFF);
}

void putCorrection(Message& m, int64_t nanoseconds) {
    const uint64_t bits = static_cast<uint64_t>(nanoseconds * 65536);
    for (size_t i = 0; i < 8; ++i) m[15 - i] = static_cast<uint8_t>((bits >> (8 * i)) & 0xFF);
}

Message announce(uint8_t clock, uint8_t priority1, uint8_t clockClass, uint8_t accuracy = 0xFE,
                 uint8_t grandmaster = 0, uint8_t steps = 0) {
    Message m = header(PTPMessageType::Announce, 64, clock, 1);
    m[47] = priority1;
    m[48] = clockClass;
    m[49] = accuracy;
    m[52] = 128;
    m[53] = 0x02;
    m[60] = grandmaster != 0 ? grandmaster : clock;
    m[62] = steps;
    return m;
}

Message delayResp(uint8_t clock, uint16_t sequenceId, int64_t t4Ns, int64_t correctionNs,
                  const PTPPortIdentity& requester) {
    Message m = header(PTPMessageType::Delay_Resp, 54, clock, sequenceId);
    putTime(m, t4Ns);
    putCorrection(m, correctionNs);
    for (size_t i = 0; i < 8; ++i) m[44 + i] = requester.clockIdentity.id[i];
    m[52] = static_cast<uint8_t>(requester.portNumber >> 8);
    m[53] = static_cast<uint8_t>(requester.portNumber & 0xFF);
    return m;
}

int64_t systemNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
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

void general(PTPSlave& slave, const Message& m) {
    slave.deliverMessage(m.data(), m.size(), 0, false);
}

/// One two-step Sync of `clock` that left at t1 and arrived at t2.
void syncPair(PTPSlave& slave, uint8_t clock, uint16_t sequenceId, int64_t t1Ns, int64_t t2Ns) {
    Message sync = header(PTPMessageType::Sync, 44, clock, sequenceId);
    sync[6] = 0x02;
    slave.deliverMessage(sync.data(), sync.size(), static_cast<uint64_t>(t2Ns), true);
    Message followUp = header(PTPMessageType::Follow_Up, 44, clock, sequenceId);
    putTime(followUp, t1Ns);
    general(slave, followUp);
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
int64_t untilFirstDelayReq(PTPSlave& slave) {
    general(slave, announce(kParent, 128, 6));
    const int64_t t1 = systemNs();
    syncPair(slave, kParent, 1, t1, t1 + kPathNs);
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
        const int64_t t3 = untilFirstDelayReq(slave);
        general(slave, delayResp(kParent, 1, t3 + kPathNs + residence, residence,
                                 slave.getPortIdentity()));

        const int64_t delay = slave.getMeanPathDelayNs();
        CAPTURE(delay);
        CHECK(std::llabs(delay - kPathNs) < kNoiseNs);
        slave.stop();
    }
}

TEST_CASE("The delay is measured once per answer and the offset follows every Sync") {
    PTPSlave slave(slaveOn(10441));
    REQUIRE(slave.start());
    const int64_t t3 = untilFirstDelayReq(slave);
    general(slave, delayResp(kParent, 1, t3 + kPathNs, 0, slave.getPortIdentity()));
    const int64_t delay = slave.getMeanPathDelayNs();
    REQUIRE(std::llabs(delay - kPathNs) < kNoiseNs);

    // The master moves by a millisecond, and nothing has been asked since.
    // Eight Syncs, which is all the offset filter remembers.
    const int64_t t1 = systemNs();
    for (uint16_t i = 0; i < 8; ++i) {
        const int64_t at = t1 + i * 125 * kMs;
        syncPair(slave, kParent, static_cast<uint16_t>(2 + i), at, at + delay + kMs);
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
    const int64_t t3 = untilFirstDelayReq(slave);
    general(slave, delayResp(kStranger, 1, t3 + 900 * kMs, 0, slave.getPortIdentity()));
    CHECK(slave.getMeanPathDelayNs() == 0);

    // Nor is one that is wrong about its own length or time.
    const Message good = delayResp(kParent, 1, t3 + kPathNs, 0, slave.getPortIdentity());
    Message tooShort = good;
    tooShort[3] = 53;
    general(slave, tooShort);
    Message tooLong = good;
    tooLong[3] = 55;
    general(slave, tooLong);
    Message noSuchTime = good;
    noSuchTime[40] = 0x3B; noSuchTime[41] = 0x9A; noSuchTime[42] = 0xCA; noSuchTime[43] = 0x00;
    general(slave, noSuchTime);
    CHECK(slave.getMeanPathDelayNs() == 0);

    // None of them used up the request.
    general(slave, good);
    CHECK(std::llabs(slave.getMeanPathDelayNs() - kPathNs) < kNoiseNs);
    slave.stop();
}

TEST_CASE("Another path to the same grandmaster does not keep a silent parent") {
    // Both relay grandmaster 9. The parent speaks once; the other, three
    // steps away, goes on. Its Announce used to renew the parent's timeout.
    PTPSlaveConfig config = slaveOn(10445);
    config.announceIntervalMs = 100;  // three of them: 300 ms
    PTPSlave slave(config);
    Station station(config.eventPort);
    REQUIRE(slave.start());

    general(slave, announce(kParent, 128, 6, 0x21, 9, 1));
    general(slave, announce(kStranger, 128, 6, 0x31, 9, 3));
    CHECK(slave.getClockAccuracy() == 0x21);

    // What says the parent was given up is that the other one is taken.
    const bool taken = waitFor(
        [&] {
            station.send(announce(kStranger, 128, 6, 0x31, 9, 3), false);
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
    REQUIRE(slave.start());

    // While it announces it is kept, well past the timeout.
    const auto speaksUntil = std::chrono::steady_clock::now() + std::chrono::milliseconds(900);
    while (std::chrono::steady_clock::now() < speaksUntil) {
        general(slave, announce(kParent, 128, 6));
        CHECK_FALSE(slave.getGrandmasterID().empty());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }

    CHECK(waitFor([&] { return slave.getGrandmasterID().empty(); }, 3000));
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
    Message request = header(PTPMessageType::Delay_Req, 44, kStranger, 40);
    Message bad = request;
    bad[3] = 43;
    station.send(bad, true);
    bad = request;
    bad[3] = 45;
    station.send(bad, true);
    bad = request;
    bad[40] = 0xFF;
    station.send(bad, true);

    // Then a good one, padded: octets after messageLength are legal. -2.5 ns.
    request[31] = 41;
    for (size_t i = 8; i < 13; ++i) request[i] = 0xFF;
    request[13] = 0xFD;
    request[14] = 0x80;
    request.insert(request.end(), 6, 0xEE);
    station.send(request, true);

    const Message response = station.nextDelayResp(5000);
    REQUIRE(response.size() == 54);
    CHECK(response[31] == 41);
    CHECK(response[51] == kStranger);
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
    Message broken = announce(kParent, 1, 6);
    broken[3] = 63;
    station.send(broken, false);
    station.send(announce(kParent, 128, 6), false);
    station.send(announce(kParent, 128, 250), false);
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

TEST_CASE("A competitor that has left is not kept alive by a worse one") {
    const uint16_t port = 10451;
    InternalClockSource clock;
    PTPMaster master(masterOn(port), clock);
    Station station(port);
    REQUIRE(master.start());

    station.send(announce(kParent, 10, 6), false);
    REQUIRE(waitFor([&] { return master.currentCompetitor().has_value(); }, 5000));
    CHECK(master.currentCompetitor()->dataset.priority1 == 10);

    const bool replaced = waitFor(
        [&] {
            station.send(announce(kStranger, 20, 6), false);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            const auto competitor = master.currentCompetitor();
            return competitor.has_value() && competitor->dataset.priority1 == 20;
        },
        4000);
    CHECK(replaced);
    master.stop();
}
