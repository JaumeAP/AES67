//
// TestSessionBook.cpp
// AES67 Linux audio
//
// The book's own listening, over the loopback. What it makes of what it heard
// is in TestDescriptionSource.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "SessionBook.h"
#include "support/FakeParts.h"
#include "support/LoopbackMulticast.h"
#include "support/OpenDescriptors.h"

#include <algorithm>
#include <string>

using namespace AES67;
using namespace AES67::LinuxAudio;
using namespace AES67::LinuxAudio::Test;

namespace {

/// Announces a session of this host's, under a hash of its own.
void announce(char id) {
    SDPSession session;
    session.sessionName = std::string("Session ") + id;
    session.sessionID = static_cast<uint64_t>(id);
    session.originAddress = "127.0.0.1";
    session.connectionAddress = "239.255.80.30";
    // RFC 2974 sec 3.
    const std::string header{'\x20', '\x00', '\x12', id, '\x7F', '\x00', '\x00', '\x01'};
    TestSupport::sendToGroup(0xEFFFFFFF, 9875, header + SDPParser::generate(session));
}

bool lists(const SessionBook& book, char id) {
    return std::any_of(book.sessions().begin(), book.sessions().end(),
                       [id](const SDPSession& session) {
                           return session.sessionName == std::string("Session ") + id;
                       });
}

}  // namespace

TEST_CASE("Opened again, a book listens on a new socket and keeps what it heard") {
    if (TestSupport::noMulticast()) return;
    SessionBook book("127.0.0.1");
    const auto tick = [&] { book.tick(SessionBook::Clock::now()); };
    tick();
    announce('A');
    REQUIRE(within(3.0, tick, [&] { return lists(book, 'A'); }));

    // Until the next tick() nobody listens: the old socket is gone.
    book.reopen();
    announce('B');
    tick();
    announce('C');
    CHECK(within(3.0, tick, [&] { return lists(book, 'C'); }));
    CHECK_FALSE(lists(book, 'B'));
    CHECK(lists(book, 'A'));

    // Each time in place of the old one.
    const int open = TestSupport::openDescriptors();
    for (int time = 0; time < 3; ++time) {
        book.reopen();
        tick();
    }
    CHECK(TestSupport::openDescriptors() == open);
}
