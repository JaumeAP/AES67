//
// TestService.cpp
// AES67 Linux audio
//
// The whole service with cards and a clock made up here and the network real,
// over the loopback: what the one card captures is sent, received and played on
// the other.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Service.h"
#include "support/FakeParts.h"

#include <netinet/in.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <cmath>
#include <cstdio>
#include <fstream>
#include <map>

using namespace AES67;
using namespace AES67::LinuxAudio;
using namespace AES67::LinuxAudio::Test;

namespace {

const std::string kGrandmaster = "00-1D-C1-FF-FE-12-34-56";
constexpr size_t kChannels = 4;

/// The description of a sender, in a file of its own, as a receiver on the
/// same host has it: the announcer does not loop its packets back.
struct DescriptionFile {
    std::string path;
    explicit DescriptionFile(const SenderSettings& sender) {
        char name[] = "/tmp/aes67-service-XXXXXX";
        const int fd = ::mkstemp(name);
        REQUIRE(fd >= 0);
        ::close(fd);
        path = name;
        std::ofstream(path) << SDPParser::generate(
            describeSender(sender, "127.0.0.1", 0, kGrandmaster, 1));
    }
    ~DescriptionFile() { std::remove(path.c_str()); }
};

SenderSettings sender(const std::string& name, const std::string& address,
                      std::vector<size_t> channels) {
    SenderSettings made;
    made.name = name;
    made.address = address;
    made.port = 45200;
    made.channels = std::move(channels);
    return made;
}

ReceiverSettings receiver(const std::string& name, const std::string& path,
                          std::vector<ChannelRoute> routes) {
    ReceiverSettings made;
    made.name = name;
    made.describedBy = DescribedBy::File;
    made.source = path;
    made.routes = std::move(routes);
    return made;
}

struct Bench {
    std::shared_ptr<FakeDevice> speakers = std::make_shared<FakeDevice>();
    std::shared_ptr<FakeDevice> microphones = std::make_shared<FakeDevice>();
    FakeClock* clock{nullptr};
    ClockStatus clockStatus{ClockState::Locked, kGrandmaster, 0, ""};
    std::string address{"127.0.0.1"};
    unsigned index{7};
    Settings settings;

    Bench() {
        speakers->played.resize(48000 * kChannels * 60);
        settings.interfaceName = "test0";
        // A tenth of a second of buffer, for a machine that builds something
        // else at the same time.
        const CardSettings card{"fake", 48000, kChannels, std::nullopt, 480, 4800};
        settings.playback = card;
        settings.capture = card;
    }

    ServiceParts parts() {
        return {[this](const CardSettings& card) {
                    return std::make_unique<FakePlayback>(card, speakers);
                },
                [this](const CardSettings& card) {
                    return std::make_unique<FakeCapture>(card, microphones);
                },
                [this](const Settings&) {
                    auto made = std::make_unique<FakeClock>(clockStatus);
                    clock = made.get();
                    return made;
                },
                [this](const std::string&) { return NetworkPlace{address, index}; }};
    }

    /// Whether a second of a channel is the tone of one of the microphones.
    bool plays(size_t channel, size_t microphone) const {
        const auto heard = speakers->lastPlayed(channel, kChannels, 48000);
        if (heard.size() < 48000) return false;
        const SineFit fit = worstTenth(heard, toneOf(microphone), 48000);
        return std::abs(fit.level - 0.5) < 0.005 && fit.residual < -80.0;
    }
};

std::string stateOf(const std::vector<StreamStatus>& streams, const std::string& name) {
    for (const auto& stream : streams) {
        if (stream.name == name) return stream.state;
    }
    return "not there";
}

/// Sends this over the loopback to a group, once.
void sendToGroup(uint32_t address, uint16_t port, const std::string& packet) {
    const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    REQUIRE(fd >= 0);
    in_addr loopback{};
    loopback.s_addr = htonl(INADDR_LOOPBACK);
    ::setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &loopback, sizeof(loopback));
    sockaddr_in group{};
    group.sin_family = AF_INET;
    group.sin_port = htons(port);
    group.sin_addr.s_addr = htonl(address);
    (void)::sendto(fd, packet.data(), packet.size(), 0,
                   reinterpret_cast<const sockaddr*>(&group), sizeof(group));
    ::close(fd);
}

/// Not every machine carries multicast on its loopback; one that does not has
/// nothing to say here. Asked of plain sockets, so that a service which hears
/// nothing is not taken for such a machine.
bool noMulticast() {
    static const bool none = [] {
        constexpr uint32_t kGroup = 0xEFFF50FA;  // 239.255.80.250
        const int fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in here{};
        here.sin_family = AF_INET;
        here.sin_addr.s_addr = htonl(INADDR_ANY);
        socklen_t size = sizeof(here);
        ip_mreq membership{};
        membership.imr_multiaddr.s_addr = htonl(kGroup);
        membership.imr_interface.s_addr = htonl(INADDR_LOOPBACK);
        const timeval patience{1, 0};
        REQUIRE(::bind(fd, reinterpret_cast<const sockaddr*>(&here), sizeof(here)) == 0);
        REQUIRE(::getsockname(fd, reinterpret_cast<sockaddr*>(&here), &size) == 0);
        ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
        ::setsockopt(fd, IPPROTO_IP, IP_ADD_MEMBERSHIP, &membership, sizeof(membership));
        sendToGroup(kGroup, ntohs(here.sin_port), "x");
        char byte = 0;
        const bool heard = ::recv(fd, &byte, 1, 0) == 1;
        ::close(fd);
        return !heard;
    }();
    if (none) MESSAGE("no multicast over the loopback on this host; nothing was checked");
    return none;
}

}  // namespace

TEST_CASE("What is captured is sent, received and played, each channel where it belongs") {
    Bench bench;
    const auto stereo = sender("Stereo", "239.255.80.1", {1, 0});
    const DescriptionFile file(stereo);
    bench.settings.senders = {stereo};
    bench.settings.receivers = {receiver("Back", file.path, {{0, 2}, {1, 0}, {1, 3}})};
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };

    const bool whole = within(15.0, tick, [&] {
        return bench.plays(2, 1) && bench.plays(0, 0) && bench.plays(3, 0);
    });
    if (noMulticast()) return;
    CHECK(whole);
    const ServiceStatus status = service.status();
    CHECK(stateOf(status.senders, "Stereo") == "sending");
    CHECK(stateOf(status.receivers, "Back") == "receiving");
    CHECK(status.receivers[0].lost == 0);
    CHECK(status.receivers[0].refused == 0);
    REQUIRE(status.playback);
    CHECK(status.playback->running);
    // And silence where nobody is routed.
    for (const float sample : bench.speakers->lastPlayed(1, kChannels, 48000)) {
        REQUIRE(sample == 0.0F);
    }
}

TEST_CASE("A sender waits for the clock, and then goes on without it") {
    Bench bench;
    bench.clockStatus = {ClockState::Unlocked, "", std::nullopt, "no grandmaster heard"};
    bench.settings.senders = {sender("One", "239.255.80.2", {0})};
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    CHECK_FALSE(within(1.0, tick, [&] {
        return stateOf(service.status().senders, "One") != "waiting";
    }));
    CHECK(service.status().senders[0].packets == 0);

    bench.clock->become({ClockState::Locked, kGrandmaster, 0, ""});
    CHECK(within(5.0, tick, [&] { return service.status().senders[0].packets > 100; }));

    bench.clock->become({ClockState::Holdover, kGrandmaster, 0, "lost"});
    const uint64_t before = service.status().senders[0].packets;
    CHECK(within(5.0, tick, [&] { return service.status().senders[0].packets > before + 500; }));
    CHECK(stateOf(service.status().senders, "One") == "sending");
    CHECK(service.status().clock.state == ClockState::Holdover);
}

TEST_CASE("A sender whose packets the network does not take says so and counts none") {
    // Nobody may send to the broadcast address without asking for it, so every
    // send fails, as on an interface that is gone.
    Bench bench;
    bench.settings.senders = {sender("Dead", "255.255.255.255", {0}),
                              sender("Good", "239.255.80.18", {1})};
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    REQUIRE(within(5.0, tick, [&] { return service.status().senders[0].refused > 100; }));
    const StreamStatus dead = service.status().senders[0];
    CHECK(dead.state == "failed");
    CHECK(dead.error.find("127.0.0.1") != std::string::npos);
    CHECK(dead.packets == 0);
    CHECK(service.status().senders[1].state == "sending");
    CHECK(service.status().senders[1].refused == 0);
}

TEST_CASE("The description names the grandmaster, and is another when that is another") {
    Rings& rings = *makeRings().release();  // outlives the engine below
    const std::unique_ptr<Rings> owner(&rings);
    CaptureEngine engine(std::make_unique<FakeCapture>(CardSettings{},
                                                       std::make_shared<FakeDevice>()));
    FakeClock clock({ClockState::Locked, kGrandmaster, 0, ""});
    SenderStream stream(sender("Named", "239.255.80.3", {0, 1}), {0, 1}, engine, rings,
                        "127.0.0.1", 5, clock);
    CHECK(stream.announcement().empty());
    stream.tick(SenderStream::Clock::now());
    const auto first = SDPParser::parseString(stream.announcement());
    REQUIRE(first);
    // RFC 7273: ptp=<version>:<gmid>:<domain>
    CHECK(stream.announcement().find("a=ts-refclk:ptp=IEEE1588-2008:" + kGrandmaster + ":5\r\n") !=
          std::string::npos);
    CHECK(stream.announcement().find("a=mediaclk:direct=0\r\n") != std::string::npos);
    CHECK(first->sessionName == "Named");
    CHECK(first->originAddress == "127.0.0.1");
    CHECK(first->numChannels == 2);

    stream.tick(SenderStream::Clock::now());
    CHECK(SDPParser::parseString(stream.announcement())->sessionVersion ==
          first->sessionVersion);

    clock.become({ClockState::Locked, "AA-BB-CC-FF-FE-00-00-01", 0, ""});
    stream.tick(SenderStream::Clock::now());
    const auto second = SDPParser::parseString(stream.announcement());
    REQUIRE(second);
    CHECK(second->ptpMasterMAC == "AA-BB-CC-FF-FE-00-00-01");
    CHECK(second->sessionID == first->sessionID);           // RFC 4566 sec 5.2: the same
    CHECK(second->sessionVersion > first->sessionVersion);  // session, changed
}

TEST_CASE("A sender that could not be announced is announced later") {
    const std::unique_ptr<Rings> rings = makeRings();
    CaptureEngine engine(std::make_unique<FakeCapture>(CardSettings{},
                                                       std::make_shared<FakeDevice>()));
    FakeClock clock({ClockState::Locked, kGrandmaster, 0, ""});
    SenderStream stream(sender("Late", "239.255.80.20", {0}), {0}, engine, *rings, "127.0.0.1", 0,
                        clock);
    auto now = SenderStream::Clock::now();

    // One more file may be opened, which is the socket it sends with.
    rlimit limit{};
    REQUIRE(::getrlimit(RLIMIT_NOFILE, &limit) == 0);
    const int next = ::dup(0);
    REQUIRE(next >= 0);
    ::close(next);
    rlimit low = limit;
    low.rlim_cur = static_cast<rlim_t>(next) + 1;
    REQUIRE(::setrlimit(RLIMIT_NOFILE, &low) == 0);
    stream.tick(now);
    REQUIRE(::setrlimit(RLIMIT_NOFILE, &limit) == 0);
    CHECK(stream.status().state == "sending");
    CHECK(stream.status().error.find("cannot announce it over SAP on 127.0.0.1") !=
          std::string::npos);

    stream.tick(now);  // not before its time
    CHECK_FALSE(stream.status().error.empty());
    now += std::chrono::seconds(6);
    stream.tick(now);
    CHECK(stream.status().error.empty());
    CHECK(stream.status().state == "sending");
}

TEST_CASE("A receiver says that announcements cannot be heard, until they can") {
    // Whoever has the port and does not share it.
    const int holder = ::socket(AF_INET, SOCK_DGRAM, 0);
    REQUIRE(holder >= 0);
    sockaddr_in port{};
    port.sin_family = AF_INET;
    port.sin_port = htons(9875);
    port.sin_addr.s_addr = htonl(INADDR_ANY);
    if (::bind(holder, reinterpret_cast<const sockaddr*>(&port), sizeof(port)) != 0) {
        ::close(holder);
        MESSAGE("something on this host listens for SAP already; nothing was checked");
        return;
    }
    Bench bench;
    ReceiverSettings waiting = receiver("Waits", "Studio A", {{0, 0}});
    waiting.describedBy = DescribedBy::Session;
    bench.settings.receivers = {waiting};
    Service service(bench.settings, bench.parts());
    auto now = Service::Clock::now();
    service.tick(now);
    CHECK(stateOf(service.status().receivers, "Waits") == "waiting");
    CHECK(service.status().receivers[0].error ==
          "cannot listen for announcements (SAP) on 127.0.0.1");
    ::close(holder);
    now += SessionBook::kRetryEvery;
    service.tick(now);
    CHECK(service.status().receivers[0].error == "no session \"Studio A\" announced yet");
}

TEST_CASE("Nobody's name is put in for a grandmaster that is not known") {
    const std::string text =
        SDPParser::generate(describeSender(sender("X", "239.255.80.4", {0}), "192.0.2.1", 0, "", 1));
    CHECK(text.find("ts-refclk") == std::string::npos);
}

TEST_CASE("A stream that cannot be played leaves the others alone") {
    Bench bench;
    const auto stereo = sender("Stereo", "239.255.80.5", {0, 1});
    const DescriptionFile file(stereo);
    bench.settings.senders = {stereo};
    bench.settings.receivers = {
        receiver("Asks for a third", file.path, {{2, 0}}),
        receiver("Has no file", "/nonexistent/x.sdp", {{0, 1}}),
        receiver("Good", file.path, {{0, 2}}),
    };
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    const bool plays = within(15.0, tick, [&] { return bench.plays(2, 0); });
    const ServiceStatus status = service.status();
    CHECK(stateOf(status.receivers, "Asks for a third") == "failed");
    CHECK(status.receivers[0].error.find("2 channels") != std::string::npos);
    CHECK(stateOf(status.receivers, "Has no file") == "waiting");
    CHECK_FALSE(status.receivers[1].error.empty());
    if (noMulticast()) return;
    CHECK(plays);
}

TEST_CASE("What can be told from the description to be impossible is refused with the reason") {
    Bench bench;
    const auto quick = [] {
        auto made = sender("Quick", "239.255.80.21", {0});
        made.ptimeUs = 125;
        return made;
    }();
    const DescriptionFile good(quick);
    const DescriptionFile elsewhere(quick);
    const auto sentTo = [&](const std::string& address) {
        std::string text = SDPParser::generate(describeSender(quick, "127.0.0.1", 0, "", 1));
        const std::string from = "c=IN IP4 239.255.80.21/32";
        const auto at = text.rfind(from);  // the media's own, which counts
        REQUIRE(at != std::string::npos);
        std::ofstream(elsewhere.path) << text.replace(at, from.size(), "c=IN " + address);
    };
    auto patient = receiver("Patient", good.path, {{0, 0}});
    auto wayward = receiver("Wayward", elsewhere.path, {{0, 1}});
    std::string expected;
    SUBCASE("a host's name") {
        sentTo("IP4 studio.example");
        expected = "studio.example";
    }
    SUBCASE("IPv6") {
        sentTo("IP6 ff0e::1");
        expected = "ff0e::1";
    }
    // 4096 slots, half of them for the delay, of six frames at 48 kHz each.
    patient.delayMs = 257;
    bench.settings.receivers = {patient, wayward};
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    CHECK(within(5.0, tick, [&] {
        const auto status = service.status();
        return stateOf(status.receivers, "Patient") == "failed" &&
               stateOf(status.receivers, "Wayward") == "failed";
    }));
    const auto status = service.status();
    CHECK(status.receivers[0].error.find("at most 256") != std::string::npos);
    CHECK(status.receivers[1].error.find(expected) != std::string::npos);

    Settings next = bench.settings;
    next.receivers[0].delayMs = 256;
    service.apply(next);
    CHECK(within(5.0, tick, [&] {
        return stateOf(service.status().receivers, "Patient") == "silent";
    }));
}

TEST_CASE("A stream that does not go with what the card made of its period is refused") {
    Bench bench;
    auto fast = sender("Fast", "239.255.80.12", {0, 1});
    fast.rate = 192000;
    const DescriptionFile file(fast);
    bench.settings.playback->period = 128;
    bench.settings.playback->buffer = 0;
    bench.settings.receivers = {receiver("Back", file.path, {{0, 0}})};
    bench.speakers->period.store(256);
    bench.speakers->present.store(false);
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    // The card is not there yet, so what was asked for is all there is to go by.
    CHECK(within(5.0, tick, [&] {
        return stateOf(service.status().receivers, "Back") == "silent";
    }));
    bench.speakers->present.store(true);
    REQUIRE(within(5.0, tick, [&] { return service.status().playback->running; }));
    CHECK(within(2.0, tick, [&] {
        return stateOf(service.status().receivers, "Back") == "failed";
    }));
    CHECK(service.status().receivers[0].error.find("a card period of 256") != std::string::npos);
}

TEST_CASE("After a change of channels the two of a stream are still together") {
    Bench bench;
    const auto stereo = sender("Stereo", "239.255.80.13", {0, 0});
    const DescriptionFile file(stereo);
    bench.settings.senders = {stereo};
    bench.settings.receivers = {receiver("Back", file.path, {{0, 0}, {1, 1}})};
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    const bool plays = within(15.0, tick, [&] { return bench.plays(0, 0) && bench.plays(1, 0); });
    if (noMulticast()) return;
    REQUIRE(plays);

    Settings next = bench.settings;
    next.receivers = {receiver("Back", file.path, {{0, 1}, {1, 2}})};
    CHECK_FALSE(service.apply(next));
    bench.speakers->playedSamples.store(0);
    REQUIRE(within(15.0, tick, [&] { return bench.plays(1, 0) && bench.plays(2, 0); }));
    const auto left = bench.speakers->lastPlayed(1, kChannels, 4800);
    const auto right = bench.speakers->lastPlayed(2, kChannels, 4800);
    // One card's channel sent twice: the same samples, or a shifted sine.
    const bool same = left == right;
    CHECK(same);
}

TEST_CASE("A card that is not there is waited for, and one that goes is opened again") {
    Bench bench;
    const auto mono = sender("Mono", "239.255.80.6", {0});
    const DescriptionFile file(mono);
    bench.settings.senders = {mono};
    bench.settings.receivers = {receiver("Back", file.path, {{0, 0}})};
    bench.speakers->present.store(false);
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    tick();
    CHECK_FALSE(service.status().playback->running);
    CHECK(service.status().playback->error == "no such card");
    CHECK(service.status().capture->running);

    bench.speakers->present.store(true);
    CHECK(within(10.0, tick, [&] { return service.status().playback->running; }));
    const bool plays = within(15.0, tick, [&] { return bench.plays(0, 0); });

    bench.speakers->present.store(false);
    CHECK(within(5.0, tick, [&] { return !service.status().playback->running; }));
    tick();
    CHECK(service.status().playback->error == "the card is gone");
    CHECK(stateOf(service.status().senders, "Mono") == "sending");
    bench.speakers->present.store(true);
    CHECK(within(10.0, tick, [&] { return service.status().playback->running; }));
    CHECK(bench.speakers->opened.load() == 2);
    if (noMulticast()) return;
    CHECK(plays);
    bench.speakers->playedSamples.store(0);
    CHECK(within(15.0, tick, [&] { return bench.plays(0, 0); }));
}

TEST_CASE("Another configuration changes the streams that differ and no other") {
    Bench bench;
    bench.settings.senders = {sender("Stays", "239.255.80.7", {0}),
                              sender("Goes", "239.255.80.8", {1}),
                              sender("Changes", "239.255.80.9", {2})};
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    const auto packetsOf = [&](const std::string& name) -> uint64_t {
        for (const auto& one : service.status().senders) {
            if (one.name == name) return one.packets;
        }
        return 0;
    };
    REQUIRE(within(5.0, tick, [&] { return packetsOf("Changes") > 1000; }));

    Settings next = bench.settings;
    next.senders = {sender("Stays", "239.255.80.7", {0}), sender("Changes", "239.255.80.9", {3, 2}),
                    sender("New", "239.255.80.10", {1})};
    CHECK_FALSE(service.apply(next));
    tick();
    CHECK(packetsOf("Stays") > 1000);
    CHECK(packetsOf("Changes") < 1000);
    CHECK(stateOf(service.status().senders, "New") == "sending");
    CHECK(stateOf(service.status().senders, "Goes") == "not there");

    next.playback->period = 240;
    CHECK(service.apply(next));
    CHECK(within(5.0, tick, [&] { return packetsOf("Stays") > 100; }));
    CHECK(packetsOf("Stays") < 1000);
}

TEST_CASE("A sender that finds no rings side by side does not disturb the others") {
    // All 128 rings, and then the eight of two senders that were not neighbours.
    Bench bench;
    std::vector<SenderSettings> senders;
    for (int i = 0; i < 32; ++i) {
        senders.push_back(sender("Sender " + std::to_string(i),
                                 "239.255.81." + std::to_string(i + 1), {0, 1, 2, 3}));
    }
    bench.settings.senders = senders;
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    const auto least = [&] {
        uint64_t packets = UINT64_MAX;
        for (const auto& one : service.status().senders) packets = std::min(packets, one.packets);
        return packets;
    };
    REQUIRE(within(10.0, tick, [&] { return least() > 1000; }));

    Settings next = bench.settings;
    next.senders.erase(next.senders.begin() + 3);
    next.senders.erase(next.senders.begin() + 1);
    next.senders.push_back(sender("Wide", "239.255.81.100", {0, 1, 2, 3, 0, 1, 2, 3}));
    CHECK_FALSE(service.apply(next));
    tick();
    const auto status = service.status();
    REQUIRE(status.senders.size() == 31);
    for (const auto& one : status.senders) {
        CHECK(one.state == "sending");
        if (one.name != "Wide") CHECK(one.packets > 1000);
    }
}

TEST_CASE("What is sent from rings that are apart arrives on the right channels") {
    Bench bench;
    bench.settings.senders = {sender("A", "239.255.80.14", {0}), sender("B", "239.255.80.15", {1}),
                              sender("C", "239.255.80.16", {2})};
    const auto wide = sender("Wide", "239.255.80.17", {3, 1});
    const DescriptionFile file(wide);
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    REQUIRE(within(5.0, tick, [&] {
        return stateOf(service.status().senders, "C") == "sending";
    }));
    Settings next = bench.settings;
    next.senders = {bench.settings.senders[1], wide};
    next.receivers = {receiver("Back", file.path, {{0, 0}, {1, 1}})};
    service.apply(next);
    const bool plays = within(15.0, tick, [&] { return bench.plays(0, 3) && bench.plays(1, 1); });
    if (noMulticast()) return;
    CHECK(plays);
}

TEST_CASE("An interface without an address is waited for") {
    Bench bench;
    bench.address.clear();
    bench.settings.senders = {sender("One", "239.255.80.11", {0})};
    Service service(bench.settings, bench.parts());
    service.tick(Service::Clock::now());
    CHECK(service.status().clock.note == "test0 has no IPv4 address");
    CHECK(service.status().playback->running);
    bench.address = "127.0.0.1";
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    CHECK(within(5.0, tick, [&] {
        return stateOf(service.status().senders, "One") == "sending";
    }));
    // Gone for a moment, as with a cable: the streams stay.
    REQUIRE(within(5.0, tick, [&] { return service.status().senders[0].packets > 1000; }));
    bench.address.clear();
    tick();
    CHECK(stateOf(service.status().senders, "One") == "sending");
    bench.address = "127.0.0.1";
    tick();
    CHECK(service.status().senders[0].packets > 1000);
}

TEST_CASE("What was heard over SAP is kept when an adapter is put back with its address") {
    // It is announced once, as if the next time were minutes away.
    if (noMulticast()) return;
    Bench bench;
    ReceiverSettings back = receiver("Back", "Kept", {{0, 0}});
    back.describedBy = DescribedBy::Session;
    bench.settings.receivers = {back};
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    tick();

    const auto announce = [](const std::string& group, uint32_t version) {
        const std::string header{"\x20\x00\x12\x34\x7F\x00\x00\x01", 8};  // RFC 2974 sec 3
        sendToGroup(0xEFFFFFFF, 9875,
                    header + SDPParser::generate(describeSender(sender("Kept", group, {0}),
                                                                "127.0.0.1", 0, kGrandmaster,
                                                                version)));
    };
    const auto receivesFrom = [&](const std::string& group) {
        const StreamStatus back = service.status().receivers[0];
        return back.state == "silent" && back.address.find(group) != std::string::npos;
    };
    announce("239.255.80.22", 1);
    REQUIRE(within(3.0, tick, [&] { return receivesFrom("239.255.80.22"); }));

    bench.index = 8;
    tick();
    CHECK_FALSE(within(1.0, tick, [&] { return !receivesFrom("239.255.80.22"); }));
    // Nor has a receiver that is new to wait for the next announcement.
    ReceiverSettings another = back;
    another.name = "Another";
    another.routes = {{0, 1}};
    bench.settings.receivers.push_back(another);
    CHECK_FALSE(service.apply(bench.settings));
    tick();
    CHECK(stateOf(service.status().receivers, "Another") == "silent");
    // And what is announced afterwards is heard.
    announce("239.255.80.23", 2);
    CHECK(within(3.0, tick, [&] { return receivesFrom("239.255.80.23"); }));
    // Another address is another network, whose sessions are not known yet.
    bench.address = "192.0.2.77";
    tick();
    CHECK(stateOf(service.status().receivers, "Back") == "waiting");
}

TEST_CASE("An adapter that is put back is another interface, whatever its address") {
    Bench bench;
    const auto one = sender("One", "239.255.80.19", {0});
    const DescriptionFile file(one);
    bench.settings.senders = {one};
    bench.settings.receivers = {receiver("Back", file.path, {{0, 0}})};
    Service service(bench.settings, bench.parts());
    const auto tick = [&] { service.tick(Service::Clock::now()); };
    const auto sent = [&] { return service.status().senders[0].packets; };
    const auto received = [&] { return service.status().receivers[0].packets; };
    REQUIRE(within(5.0, tick, [&] { return sent() > 1000; }));
    if (!noMulticast()) REQUIRE(within(5.0, tick, [&] { return received() > 1000; }));

    // Every socket is a new one, so both count from the start again.
    bench.index = 8;
    tick();
    CHECK(sent() < 1000);
    CHECK(received() < 1000);
    CHECK(within(5.0, tick, [&] { return sent() > 100; }));
    if (!noMulticast()) CHECK(within(5.0, tick, [&] { return received() > 100; }));
}
