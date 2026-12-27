//
// TestSAPListenerSocket.cpp
// AES67 macOS Driver
//
// The SAP listener on its socket, over the loopback. What it reads out of a
// packet and what it keeps of it is in TestSAPListener, which needs no network.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/SAPListener.h"
#include "support/LoopbackMulticast.h"
#include "support/OpenDescriptors.h"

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

/// RFC 2974 sec 3: the flags, no authentication, a hash and the source.
std::string packet(bool deletion, const std::string& body) {
    return std::string{deletion ? '\x24' : '\x20', '\0', '\x12', '\x34', '\x7F', '\0', '\0',
                       '\x01'} + body;
}

} // namespace

TEST_CASE("Callbacks hear of a repeat, and that it is one") {
    // Whoever keeps a list of its own has to know that a session is still
    // there, and whoever follows changes has to know that there is none.
    if (TestSupport::noMulticast()) return;
    std::mutex mutex;
    std::vector<bool> repeats;
    SAPListener listener;
    listener.registerAnnouncementCallback([&](const SAPAnnouncement& heard) {
        const std::lock_guard<std::mutex> lock(mutex);
        if (heard.sessionDescription == kSDP) repeats.push_back(heard.isRepeat);
    });
    REQUIRE(listener.initialize("127.0.0.1"));
    REQUIRE(listener.start());
    const auto count = [&] {
        const std::lock_guard<std::mutex> lock(mutex);
        return repeats.size();
    };

    for (const bool deletion : {false, false, true, false}) {
        const size_t before = count();
        TestSupport::sendToGroup(0xEFFFFFFF, 9875, packet(deletion, deletion ? "" : kSDP));
        for (int i = 0; !deletion && count() == before && i < 300; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    listener.stop();
    CHECK(repeats == std::vector<bool>{false, true, false});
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
    listener.stop();
    CHECK(TestSupport::openDescriptors() == before);
}
