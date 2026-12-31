//
// TestPTPMasterSettings.cpp
// PTP master configuration: search order, round trip, and what a missing or
// malformed file leaves behind. Had no tests.
//
// The default matters more than it looks. masterCapable is false, and that is
// the behaviour this driver had before the feature existed: slave-only. Every
// path that fails to read a setting has to land back on that, because a driver
// that decides to become a grandmaster by accident disciplines a whole network
// to the wrong clock.
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPMasterSettings.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <unistd.h>

using AES67::PTPMasterSettings;
using AES67::PTPMasterSettingsManager;

namespace {

/// A file this test owns, pointed at through AES67_PTP_MASTER_CONFIG_PATH.
///
/// That environment variable is the first entry in the search order, and it is
/// the only seam the manager offers: its constructor resolves the path itself
/// rather than taking one. Which makes the variable a testing seam by
/// accident, and a deployment one on purpose.
struct TempConfig {
    std::string path;

    explicit TempConfig(const std::string& contents)
        : path(std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp")
             + "/aes67-ptp-master-test.json") {
        std::ofstream out(path);
        out << contents;
        out.close();
        setenv("AES67_PTP_MASTER_CONFIG_PATH", path.c_str(), 1);
    }
    ~TempConfig() {
        unsetenv("AES67_PTP_MASTER_CONFIG_PATH");
        std::remove(path.c_str());
    }
};

}  // namespace

TEST_CASE("A forced master starts with PTP off until the file names ptpEnabled") {
    PTPMasterSettings fresh;   // no file: load() gives the defaults, not named
    CHECK(AES67::withPTPEnabledDefault(fresh, true).ptpEnabled == false);
    CHECK(AES67::withPTPEnabledDefault(fresh, false).ptpEnabled == true);

    PTPMasterSettings named;
    named.ptpEnabled = true;
    named.ptpEnabledSaved = true;   // the file says on
    CHECK(AES67::withPTPEnabledDefault(named, true).ptpEnabled == true);
}

TEST_CASE("The defaults turn the PTP clock on and master capability off") {
    const PTPMasterSettings defaults;

    CHECK(defaults.masterCapable == false);
    CHECK(defaults.ptpEnabled);
    CHECK(defaults.requireLock == false);
    CHECK(defaults.clockSourceKind == "internal");
    CHECK(defaults.lockToDeviceUID.empty());

    // The dataset: every one of these is what the code had compiled in
    // before it could be set, so a file from an older build reads the same
    // as it always did.
    CHECK(defaults.priority1 == 128);
    CHECK(defaults.priority2 == 128);
    CHECK(defaults.clockClass == 248);
    CHECK(defaults.clockAccuracy == 0xFE);
    // -3 is 125 ms and 0 is one second: the exponent is what is stored, and
    // the millisecond figures are what it renders to.
    CHECK(defaults.logSyncInterval == -3);
    CHECK(defaults.logAnnounceInterval == 0);
    CHECK(defaults.syncIntervalMs() == doctest::Approx(125.0));
    CHECK(defaults.announceIntervalMs() == doctest::Approx(1000.0));
    CHECK(defaults.delayReqIntervalMs == 1000);
    CHECK(defaults.delayMechanism == "e2e");
    CHECK(defaults.dscp == -1);
}

TEST_CASE("The environment override wins over the installed locations") {
    // getConfigSearchPaths() is private, so the order is checked through what
    // the manager actually resolves to rather than by reading the list.
    // AES67_PTP_MASTER_CONFIG_PATH is first in that order, which is what makes
    // it usable both for tests and for a deployment that keeps its config
    // somewhere else.
    TempConfig cfg(R"({ "masterCapable": true })");

    PTPMasterSettingsManager manager;
    CHECK(manager.getConfigPath() == cfg.path);
    CHECK(manager.load().masterCapable);
}

TEST_CASE("A missing file leaves the defaults untouched") {
    setenv("AES67_PTP_MASTER_CONFIG_PATH", "/nonexistent/aes67/ptp_master.json", 1);
    PTPMasterSettingsManager manager;
    const PTPMasterSettings settings = manager.load();
    unsetenv("AES67_PTP_MASTER_CONFIG_PATH");

    CHECK(settings.masterCapable == false);
    CHECK(settings.clockSourceKind == "internal");
}

TEST_CASE("Fields present in the file are read") {
    TempConfig cfg(R"({
  "masterCapable": true,
  "ptpEnabled": true,
  "requireLock": true,
  "clockSourceKind": "device",
  "lockToDeviceUID": "AppleUSBAudioEngine:Focusrite"
})");

    PTPMasterSettingsManager manager;
    const PTPMasterSettings settings = manager.load();

    CHECK(settings.masterCapable);
    CHECK(settings.ptpEnabled);
    CHECK(settings.requireLock);
    CHECK(settings.clockSourceKind == "device");
    CHECK(settings.lockToDeviceUID == "AppleUSBAudioEngine:Focusrite");
}

TEST_CASE("Fields absent from the file keep their defaults") {
    // A partial file is the normal case after adding a setting: the file on
    // disk predates it. Every missing field has to fall back rather than
    // arriving as false or empty by accident.
    TempConfig cfg(R"({ "clockSourceKind": "device" })");

    PTPMasterSettingsManager manager;
    const PTPMasterSettings settings = manager.load();

    CHECK(settings.clockSourceKind == "device");
    CHECK(settings.masterCapable == false);
    CHECK(settings.ptpEnabled);
    CHECK(settings.requireLock == false);
}

TEST_CASE("A file that turns the PTP clock off keeps it off") {
    TempConfig cfg(R"({ "ptpEnabled": false })");

    PTPMasterSettingsManager manager;
    CHECK(manager.load().ptpEnabled == false);
}

TEST_CASE("An existing file that cannot be read turns the PTP clock off") {
    // A file that is there but unreadable may hold "ptpEnabled": false, so
    // it must not fall back to the on-by-default. Permission bits do not stop
    // root, so the case is skipped when the suite runs as root.
    if (geteuid() == 0) {
        MESSAGE("skipped: running as root, which reads a mode-000 file");
        return;
    }
    TempConfig cfg(R"({ "ptpEnabled": false })");
    std::filesystem::permissions(cfg.path, std::filesystem::perms::none);

    PTPMasterSettingsManager manager;
    CHECK(manager.load().ptpEnabled == false);
}

namespace {

/// What the settings path holds in a test that is not a file.
enum class Entry { EmptyDirectory, DanglingLink, LinkToDirectory };

/// Replaces the file that TempConfig wrote with the entry asked for.
void makeEntry(const std::string& path, Entry kind) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove(path + ".missing-target", ec);   // left by an earlier run
    switch (kind) {
    case Entry::EmptyDirectory:
        std::filesystem::create_directory(path);
        break;
    case Entry::DanglingLink:
        std::filesystem::create_symlink(path + ".missing-target", path);
        break;
    case Entry::LinkToDirectory:
        std::filesystem::create_directory(path + ".target");
        std::filesystem::create_symlink(path + ".target", path);
        break;
    }
}

/// Removes what makeEntry made, whatever the test left of it.
void removeEntry(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
    std::filesystem::remove(path + ".target", ec);
    std::filesystem::remove(path + ".missing-target", ec);   // a write through the link creates it
    std::filesystem::remove(path + ".tmp", ec);
}

}  // namespace

TEST_CASE("A directory at the settings path turns the PTP clock off") {
    TempConfig cfg("");
    makeEntry(cfg.path, Entry::EmptyDirectory);

    PTPMasterSettingsManager manager;
    CHECK(manager.load().ptpEnabled == false);
    removeEntry(cfg.path);
}

TEST_CASE("Saving does not replace a symlink to a directory") {
    TempConfig cfg("");
    makeEntry(cfg.path, Entry::LinkToDirectory);

    PTPMasterSettingsManager manager;
    CHECK_FALSE(manager.save(PTPMasterSettings{}));
    CHECK(std::filesystem::is_symlink(cfg.path));
    removeEntry(cfg.path);
}

TEST_CASE("A failed write beside a dangling link leaves the link where it was") {
    TempConfig cfg("");
    makeEntry(cfg.path, Entry::DanglingLink);
    std::filesystem::create_directory(cfg.path + ".tmp");   // the file cannot be opened

    PTPMasterSettingsManager manager;
    CHECK_FALSE(manager.save(PTPMasterSettings{}));
    CHECK(std::filesystem::is_symlink(cfg.path));
    removeEntry(cfg.path);
}

TEST_CASE("Saving replaces a dangling symlink at the settings path") {
    TempConfig cfg("");
    makeEntry(cfg.path, Entry::DanglingLink);

    PTPMasterSettingsManager manager;
    PTPMasterSettings settings;
    settings.ptpEnabled = false;
    CHECK(manager.save(settings));
    CHECK(std::filesystem::is_regular_file(cfg.path));
    CHECK(PTPMasterSettingsManager().load().ptpEnabled == false);
    removeEntry(cfg.path);
}

TEST_CASE("Saving does not replace a directory that holds something") {
    TempConfig cfg("");
    makeEntry(cfg.path, Entry::EmptyDirectory);
    std::ofstream(cfg.path + "/keep") << "x";

    PTPMasterSettingsManager manager;
    PTPMasterSettings settings;
    CHECK_FALSE(manager.save(settings));
    CHECK(std::filesystem::is_directory(cfg.path));
    std::filesystem::remove_all(cfg.path);
}

TEST_CASE("A directory on the home search path turns the PTP clock off when no file exists") {
    // The system path is searched too: when a settings file is there, this case
    // would read that one instead, so it is skipped.
    const std::string systemFile = "/Library/Application Support/AES67Driver/ptp_master.json";
    std::error_code ec;
    if (std::filesystem::exists(systemFile, ec)) {
        MESSAGE("skipped: a settings file exists at the system path");
        return;
    }
    const std::string base = std::string(std::getenv("TMPDIR") ? std::getenv("TMPDIR") : "/tmp")
                             + "/aes67-ptp-home-test";
    std::filesystem::remove_all(base);
    std::filesystem::create_directories(
        base + "/Library/Application Support/AES67Driver/ptp_master.json");

    const char* savedHome = std::getenv("HOME");
    const std::string home = savedHome ? savedHome : "";
    setenv("HOME", base.c_str(), 1);
    setenv("AES67_PTP_MASTER_CONFIG_PATH", (base + "/missing/ptp_master.json").c_str(), 1);

    CHECK(PTPMasterSettingsManager().load().ptpEnabled == false);

    unsetenv("AES67_PTP_MASTER_CONFIG_PATH");
    setenv("HOME", home.c_str(), 1);
    std::filesystem::remove_all(base);
}

TEST_CASE("A dangling symlink at the settings path turns the PTP clock off") {
    TempConfig cfg("");
    makeEntry(cfg.path, Entry::DanglingLink);

    PTPMasterSettingsManager manager;
    CHECK(manager.load().ptpEnabled == false);
    removeEntry(cfg.path);
}

TEST_CASE("Saving and loading round-trips every field") {
    TempConfig cfg("{}");

    PTPMasterSettings written;
    written.masterCapable = true;
    written.ptpEnabled = false;   // not the default, or the trip proves nothing
    written.requireLock = false;
    written.clockSourceKind = "device";
    written.lockToDeviceUID = "SomeDevice:1234";
    written.priority1 = 100;
    written.priority2 = 90;
    written.clockClass = 13;
    written.clockAccuracy = 0x21;
    written.logSyncInterval = -2;   // 250 ms
    written.logAnnounceInterval = 1; // 2 s
    written.delayReqIntervalMs = 125;
    written.delayMechanism = "p2p";
    written.dscp = 46;

    PTPMasterSettingsManager manager;
    REQUIRE(manager.save(written));

    const PTPMasterSettings read = manager.load();
    CHECK(read.masterCapable == written.masterCapable);
    CHECK(read.ptpEnabled == written.ptpEnabled);
    CHECK(read.requireLock == written.requireLock);
    CHECK(read.clockSourceKind == written.clockSourceKind);
    CHECK(read.lockToDeviceUID == written.lockToDeviceUID);
    CHECK(read.priority1 == written.priority1);
    CHECK(read.priority2 == written.priority2);
    CHECK(read.clockClass == written.clockClass);
    CHECK(read.clockAccuracy == written.clockAccuracy);
    CHECK(read.logSyncInterval == written.logSyncInterval);
    CHECK(read.logAnnounceInterval == written.logAnnounceInterval);
    CHECK(read.delayReqIntervalMs == written.delayReqIntervalMs);
    CHECK(read.delayMechanism == written.delayMechanism);
    CHECK(read.dscp == written.dscp);
}

TEST_CASE("A negative DSCP survives the round trip, because it means unmarked") {
    TempConfig cfg("{}");

    PTPMasterSettings written;
    written.dscp = -1;

    PTPMasterSettingsManager manager;
    REQUIRE(manager.save(written));
    CHECK(manager.load().dscp == -1);
}

TEST_CASE("A field that is not a number keeps its default") {
    TempConfig cfg("{\n  \"priority1\": \"one hundred\",\n  \"clockClass\": 6\n}\n");

    PTPMasterSettingsManager manager;
    const PTPMasterSettings settings = manager.load();

    // The bad one is left alone and the good one beside it still reads:
    // this file is edited by hand as often as it is written by the app.
    CHECK(settings.priority1 == 128);
    CHECK(settings.clockClass == 6);
}

TEST_CASE("A malformed file falls back to the defaults rather than half-reading it") {
    TempConfig cfg("this is not json at all");

    PTPMasterSettingsManager manager;
    const PTPMasterSettings settings = manager.load();

    CHECK(settings.masterCapable == false);
    CHECK(settings.clockSourceKind == "internal");
}


TEST_CASE("A rate milliseconds cannot express survives a round trip") {
    // Sixteen Sync a second is 62.5 ms. Stored as an int of milliseconds it
    // came back as 62 or 63, which is not a legal interval at all and which
    // PTPMaster then rounded again on the way to the wire. As an exponent it
    // is -4, and -4 is what comes back.
    const TempConfig temp("{}\n");
    PTPMasterSettingsManager manager;

    PTPMasterSettings written;
    written.logSyncInterval = -4;

    REQUIRE(manager.save(written));
    const PTPMasterSettings read = PTPMasterSettingsManager().load();

    CHECK(read.logSyncInterval == -4);
    CHECK(read.syncIntervalMs() == doctest::Approx(62.5));
}

TEST_CASE("A file written before the exponent existed is still read") {
    // ManagerApp writes syncIntervalMs and announceIntervalMs, and so did
    // every build before this one. Losing them would put a configured master
    // back to the defaults on the first read, silently.
    const TempConfig temp(
        "{\n"
        "  \"masterCapable\": true,\n"
        "  \"syncIntervalMs\": 250,\n"
        "  \"announceIntervalMs\": 2000\n"
        "}\n");

    const PTPMasterSettings read = PTPMasterSettingsManager().load();

    CHECK(read.masterCapable);
    CHECK(read.logSyncInterval == -2);
    CHECK(read.logAnnounceInterval == 1);
}


TEST_CASE("A raw exponent that would wrap the int8_t is clamped, not wrapped") {
    // The severe one: narrowing a JSON int straight to int8_t wraps under
    // C++20's own rule, and 200 wraps to -56 -- which used to reach
    // PTPMaster's constructor as a legitimate-looking exponent, and -56 is a
    // period of zero nanoseconds. A zero period pins the transmit loop at
    // "now" forever: a busy loop flooding the segment with Sync and
    // Follow_Up at real-time priority. 30000 wraps the other way, to 48,
    // which is a period of about 272 years -- PTP silently disabled instead.
    const TempConfig high("{\n  \"logSyncInterval\": 200\n}\n");
    const PTPMasterSettings readHigh = PTPMasterSettingsManager().load();
    CHECK(readHigh.logSyncInterval >= -9);
    CHECK(readHigh.logSyncInterval <= 21);
    CHECK(readHigh.logSyncInterval != -56);

    const TempConfig low("{\n  \"logAnnounceInterval\": 30000\n}\n");
    const PTPMasterSettings readLow = PTPMasterSettingsManager().load();
    CHECK(readLow.logAnnounceInterval >= -9);
    CHECK(readLow.logAnnounceInterval <= 21);
    CHECK(readLow.logAnnounceInterval != 48);
}

TEST_CASE("An in-range exponent outside what a port should follow is clamped too") {
    // Not every int8_t is an interval to follow, per Profiles/PtpIntervals.h:
    // -56 fits in an int8_t without wrapping anything, and would still be a
    // zero-nanosecond period if it reached PTPMaster unclamped. Clamping to
    // int8_t's own range alone would have let this one through.
    const TempConfig temp("{\n  \"logSyncInterval\": -56\n}\n");
    const PTPMasterSettings read = PTPMasterSettingsManager().load();

    CHECK(read.logSyncInterval >= -9);
    CHECK(read.logSyncInterval <= 21);
}
