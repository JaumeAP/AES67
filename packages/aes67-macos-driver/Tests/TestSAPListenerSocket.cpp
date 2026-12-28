//
// TestSAPListenerSocket.cpp
// AES67 macOS Driver
//
// The SAP listener on its socket, over the loopback. What it reads out of a
// packet is in TestSAPListener and what it keeps of it in TestSAPSessionList,
// which need no network.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/Discovery/SAPToDirectory.h"
#include "support/LoopbackMulticast.h"
#include "support/OpenDescriptors.h"
#include "support/SapPacket.h"

#include <fcntl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace AES67;

namespace {

const std::string kSDP =
    "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=Studio Mic 1\r\nc=IN IP4 239.1.1.1/32\r\n"
    "t=0 0\r\nm=audio 5004 RTP/AVP 97\r\na=rtpmap:97 L24/48000/8\r\n";

} // namespace

TEST_CASE("Callbacks hear of a repeat and of a withdrawal, and which it is") {
    // Whoever keeps a list of its own has to know that a session is still
    // there or that it ended, and whoever follows changes has to know that
    // there is none.
    if (TestSupport::noMulticast()) return;
    uint8_t hash = 0;
    std::string goodbye;
    SUBCASE("by its hash") { hash = 0x34; }
    SUBCASE("without one, by the o= line") { goodbye = "o=- 1 1 IN IP4 127.0.0.1\r\n"; }
    std::mutex mutex;
    std::vector<std::string> told;
    SessionDirectory directory;
    std::vector<size_t> listed;
    std::vector<size_t> announced;  // as the driver asks for it, from the callback
    SAPListener listener;
    listener.registerAnnouncementCallback([&](const SAPAnnouncement& heard) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (heard.sessionDescription != kSDP) return;
        told.push_back(heard.isDeletion ? "withdrawn" : heard.isRepeat ? "repeat" : "news");
        offerAnnouncement(directory, heard);
        listed.push_back(directory.size());
        const auto all = listener.getDiscoveredStreams();
        announced.push_back(static_cast<size_t>(
            std::count_if(all.begin(), all.end(), [](const SAPAnnouncement& one) {
                return one.sessionDescription == kSDP;
            })));
    });
    REQUIRE(listener.initialize("127.0.0.1"));
    REQUIRE(listener.start());
    const auto count = [&] {
        const std::lock_guard<std::mutex> lock(mutex);
        return told.size();
    };

    for (const bool deletion : {false, false, true, false}) {
        const size_t before = count();
        TestSupport::sendToGroup(0xEFFFFFFF, 9875,
                                 TestSupport::sapPacket(hash, deletion ? goodbye : kSDP, deletion));
        for (int i = 0; count() == before && i < 300; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    listener.stop();
    CHECK(told == std::vector<std::string>{"news", "repeat", "withdrawn", "news"});
    CHECK(listed == std::vector<size_t>{1, 1, 0, 1});
    CHECK(announced == std::vector<size_t>{1, 1, 0, 1});
}

TEST_CASE("Whoever asked to be called every second is, though nothing is heard") {
    if (TestSupport::noMulticast()) return;
    std::atomic<int> calls{0};
    SAPListener listener;
    listener.registerPeriodicCallback([&] { ++calls; });
    REQUIRE(listener.initialize("127.0.0.1"));
    REQUIRE(listener.start());
    for (int i = 0; calls < 3 && i < 500; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK(calls == 3);
    // Nor more often when much is heard.
    for (int i = 0; i < 50; ++i) TestSupport::sendToGroup(0xEFFFFFFF, 9875, "?");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK(calls <= 4);
    listener.stop();
}

TEST_CASE("A listener that could not listen leaves nothing open and can be asked again") {
    if (TestSupport::noMulticast()) return;
    const int before = TestSupport::openDescriptors();
    SAPListener listener;
    // An address of nobody's here (RFC 5737), so no group can be joined on it.
    CHECK_FALSE(listener.initialize("192.0.2.77"));
    CHECK(TestSupport::openDescriptors() == before);
    CHECK_FALSE(listener.start());
    REQUIRE(listener.initialize("127.0.0.1"));
    REQUIRE(listener.start());
    CHECK(TestSupport::openDescriptors() == before + 1);
    listener.stop();
    CHECK(TestSupport::openDescriptors() == before);

    // Another socket of the program's gets the number that is free now, and a
    // second stop() leaves it alone.
    const int other = ::socket(AF_INET, SOCK_DGRAM, 0);
    listener.stop();
    CHECK(::fcntl(other, F_GETFD) >= 0);
    ::close(other);
}

TEST_CASE("A listener has one socket, and none once it is stopped") {
    if (TestSupport::noMulticast()) return;
    const int before = TestSupport::openDescriptors();
    SAPListener listener;
    REQUIRE(listener.initialize("127.0.0.1"));
    SUBCASE("it was never started") {}
    SUBCASE("it was initialized twice") { REQUIRE(listener.initialize("127.0.0.1")); }
    SUBCASE("it was initialized again while it ran") {
        REQUIRE(listener.start());
        REQUIRE(listener.initialize("127.0.0.1"));
        CHECK(listener.start());
    }
    CHECK(TestSupport::openDescriptors() == before + 1);
    listener.stop();
    CHECK(TestSupport::openDescriptors() == before);
}
