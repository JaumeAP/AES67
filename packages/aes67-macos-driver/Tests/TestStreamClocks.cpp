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

struct Noted : DomainClocks {
    std::vector<std::string> calls;
    std::set<int> locked;

    std::vector<PTPRoleConstraint> roles;   // the role each start was given

    void start(int domain, PTPRoleConstraint role) override {
        calls.push_back("start " + std::to_string(domain));
        roles.push_back(role);
    }
    void stop(int domain) override { calls.push_back("stop " + std::to_string(domain)); }
    PTPDiagnostics diagnostics(int domain) const override {
        PTPDiagnostics of;
        of.isLocked = locked.count(domain) != 0;
        return of;
    }
    void setEnabled(bool enabled) override { calls.push_back(enabled ? "on" : "off"); }
    std::optional<uint64_t> lockedTime(int domain) const override { return 100 + domain; }

    /// What was called since the last time.
    std::vector<std::string> news() { return std::exchange(calls, {}); }
};

using Calls = std::vector<std::string>;

} // namespace

TEST_CASE("Only A Lock That Is Required Is Waited For") {
    Noted noted;
    StreamClocks clocks(noted);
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
    StreamClocks clocks(noted);
    clocks.need({0}, PTPRoleConstraint::Any);
    CHECK(noted.news().empty());   // PTP is off

    clocks.setEnabled(true);
    clocks.need({-1, 0, 5}, PTPRoleConstraint::Any);
    CHECK(noted.news() == Calls{"on", "start 0", "start 5"});
    clocks.need({5, 7}, PTPRoleConstraint::Any);
    CHECK(noted.news() == Calls{"start 7"});
    clocks.need({}, PTPRoleConstraint::Any);
    CHECK(noted.news().empty());

    clocks.setEnabled(false);
    CHECK(noted.news() == Calls{"off", "stop 0", "stop 5", "stop 7"});
    clocks.need({0}, PTPRoleConstraint::Any);
    clocks.stopAll();
    CHECK(noted.news().empty());
    clocks.setEnabled(true);
    clocks.need({0}, PTPRoleConstraint::Any);
    CHECK(noted.news() == Calls{"on", "start 0"});

    // And until its owner goes.
    clocks.stopAll();
    CHECK(noted.news() == Calls{"stop 0"});
}

TEST_CASE("The PTP Role Of The Profile Reaches The Clock It Starts") {
    Noted noted;
    StreamClocks clocks(noted);
    clocks.setEnabled(true);
    clocks.need({0}, PTPRoleConstraint::ForcedMaster);
    clocks.need({1}, PTPRoleConstraint::ForcedSlave);
    CHECK(noted.roles == std::vector<PTPRoleConstraint>{PTPRoleConstraint::ForcedMaster,
                                                       PTPRoleConstraint::ForcedSlave});
}

TEST_CASE("What Is Asked Of A Clock Is Asked Of That Of Its Domain") {
    Noted noted;
    noted.locked = {5};
    const StreamClocks clocks(noted);
    CHECK(clocks.diagnostics(5).isLocked);
    CHECK_FALSE(clocks.diagnostics(0).isLocked);
    const auto five = clocks.referenceFor(5);
    const auto none = clocks.referenceFor(0);
    CHECK(five() == 105);
    CHECK(none() == 100);
}
