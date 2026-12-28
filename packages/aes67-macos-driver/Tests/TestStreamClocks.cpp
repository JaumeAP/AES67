//
// TestStreamClocks.cpp
// AES67 macOS Driver
//
// Which PTP clocks run for a set of streams, and which stream has to wait for
// one: the rules, with clocks that are only noted down.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/StreamClocks.h"

#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace AES67;

namespace {

struct Noted {
    std::vector<std::string> calls;
    std::set<int> locked;

    DomainClocks clocks() {
        return {[this](int domain) { calls.push_back("start " + std::to_string(domain)); },
                [this](int domain) { calls.push_back("stop " + std::to_string(domain)); },
                [this](int domain) { return locked.count(domain) != 0; }};
    }
    /// What was called since the last time.
    std::vector<std::string> news() { return std::exchange(calls, {}); }
};

using Calls = std::vector<std::string>;

} // namespace

TEST_CASE("Only A Lock That Is Required Is Waited For") {
    Noted noted;
    StreamClocks clocks(noted.clocks());
    CHECK(clocks.admits(0));
    clocks.setRequireLock(true);
    CHECK(clocks.admits(0));   // with PTP off there is no lock to come
    clocks.setEnabled(true);
    CHECK_FALSE(clocks.admits(0));
    CHECK(clocks.admits(-1));

    noted.locked = {0};
    CHECK(clocks.admits(0));
    CHECK_FALSE(clocks.admits(1));
    clocks.setRequireLock(false);
    CHECK(clocks.admits(1));
}

TEST_CASE("A Clock Runs From Its First Stream Until PTP Is Off") {
    Noted noted;
    StreamClocks clocks(noted.clocks());
    clocks.need({0});
    CHECK(noted.news().empty());   // PTP is off

    clocks.setEnabled(true);
    clocks.need({-1, 0, 5});
    CHECK(noted.news() == Calls{"start 0", "start 5"});
    clocks.need({5, 7});
    CHECK(noted.news() == Calls{"start 7"});
    clocks.need({});
    CHECK(noted.news().empty());

    clocks.setEnabled(false);
    clocks.need({0});
    CHECK(noted.news().empty());
    clocks.stopAll();
    CHECK(noted.news() == Calls{"stop 0", "stop 5", "stop 7"});
    clocks.stopAll();
    CHECK(noted.news().empty());
    clocks.setEnabled(true);
    clocks.need({0});
    CHECK(noted.news() == Calls{"start 0"});
}

TEST_CASE("What Is Asked Of A Clock Is Asked Of That Of Its Domain") {
    Noted noted;
    DomainClocks asked = noted.clocks();
    std::vector<bool> enabled;
    asked.setEnabled = [&](bool on) { enabled.push_back(on); };
    asked.diagnostics = [](int domain) {
        PTPDiagnostics of;
        of.isLocked = domain == 5;
        return of;
    };
    asked.lockedTime = [](int domain) { return std::optional<uint64_t>(100 + domain); };
    StreamClocks clocks(asked);

    clocks.setEnabled(true);
    clocks.setEnabled(false);
    CHECK(enabled == std::vector<bool>{true, false});
    CHECK(clocks.diagnostics(5).isLocked);
    CHECK_FALSE(clocks.diagnostics(0).isLocked);
    const auto five = clocks.referenceFor(5);
    const auto none = clocks.referenceFor(0);
    CHECK(five() == 105);
    CHECK(none() == 100);
}
