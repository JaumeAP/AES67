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
    std::string master;
    PTPDiagnostics::Role role{PTPDiagnostics::Role::Slave};

    std::vector<PTPRoleConstraint> roles;   // the role each start was given

    void start(int domain, PTPRoleConstraint role) override {
        calls.push_back("start " + std::to_string(domain));
        roles.push_back(role);
    }
    void stop(int domain) override { calls.push_back("stop " + std::to_string(domain)); }
    PTPDiagnostics diagnostics(int domain) const override {
        PTPDiagnostics of;
        of.isLocked = locked.count(domain) != 0;
        of.masterClockID = master;
        of.role = role;
        return of;
    }
    void setEnabled(bool enabled) override { calls.push_back(enabled ? "on" : "off"); }
    std::optional<uint64_t> lockedTime(int domain) const override { return 100 + domain; }

    /// What was called since the last time.
    std::vector<std::string> news() { return std::exchange(calls, {}); }
};

using Calls = std::vector<std::string>;

/// The grandmaster of a domain as the listing of the senders sees it: refreshed
/// from the clock first, then read.
FollowedGrandmaster followedOf(StreamClocks& clocks, int domain) {
    clocks.refresh(domain);
    return clocks.followed(domain);
}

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

TEST_CASE("Switching PTP Off Keeps The Date Of The Last Grandmaster Change") {
    Noted noted;
    noted.master = "00:1d:c1:ff:fe:12:34:56";
    StreamClocks clocks(noted, [] { return uint64_t{1000}; });
    clocks.setEnabled(true);
    noted.locked = {0};
    const uint64_t before = followedOf(clocks, 0).since;

    clocks.setEnabled(false);
    const FollowedGrandmaster off = followedOf(clocks, 0);
    CHECK(off.identity.empty());
    CHECK(off.since == before + 1);   // stopping drops the grandmaster: that is a change, one second on
}

TEST_CASE("A Domain Never Refreshed Has No Date Yet") {
    Noted noted;
    StreamClocks clocks(noted, [] { return uint64_t{1000}; });
    clocks.setEnabled(true);
    CHECK(clocks.followed(5).since == 0);   // read alone changes nothing
    CHECK(followedOf(clocks, 5).since == 1000);
}

TEST_CASE("The Grandmaster Is The One Of The Last Lock") {
    Noted noted;
    noted.master = "00:1d:c1:ff:fe:12:34:56";
    StreamClocks clocks(noted, [] { return uint64_t{1000}; });
    noted.locked = {0};
    CHECK(followedOf(clocks, 0).identity.empty());   // PTP is off
    clocks.setEnabled(true);
    CHECK(followedOf(clocks, -1).identity.empty());
    CHECK(followedOf(clocks, 5).identity.empty());   // heard, and not locked to
    CHECK(followedOf(clocks, 5).since == 1000);      // this run's start, never changed

    const FollowedGrandmaster first = followedOf(clocks, 0);
    CHECK(first.identity == "00-1D-C1-FF-FE-12-34-56");
    CHECK(first.since > 0);
    CHECK(followedOf(clocks, 0).since == first.since);

    // The lock goes, and another one is heard: the timestamps still count by
    // the first until there is a lock to the second.
    noted.locked = {};
    noted.master = "00:1d:c1:ff:fe:00:00:02";
    CHECK(followedOf(clocks, 0).identity == first.identity);
    CHECK(followedOf(clocks, 0).since == first.since);
    noted.locked = {0};
    const FollowedGrandmaster second = followedOf(clocks, 0);
    CHECK(second.identity == "00-1D-C1-FF-FE-00-00-02");
    CHECK(second.since > first.since);

    // This host takes over, and what it says of itself is no identity.
    noted.role = PTPDiagnostics::Role::Master;
    noted.master = "SELF (acting as grandmaster)";
    const FollowedGrandmaster none = followedOf(clocks, 0);
    CHECK(none.identity.empty());
    CHECK(none.since > second.since);
}

TEST_CASE("Turning PTP Off Forgets The Grandmaster") {
    Noted noted;
    noted.master = "00:1d:c1:ff:fe:12:34:56";
    noted.locked = {0};
    StreamClocks clocks(noted);
    clocks.setEnabled(true);
    const FollowedGrandmaster first = followedOf(clocks, 0);
    REQUIRE_FALSE(first.identity.empty());

    clocks.setEnabled(false);
    noted.locked = {};
    clocks.setEnabled(true);
    CHECK(followedOf(clocks, 0).identity.empty());
    CHECK(followedOf(clocks, 0).since > first.since);
}
