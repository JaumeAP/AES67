//
// TestOptions.cpp
// AES67 Linux PTP daemon
//
// The command line, which decides what this box announces itself to be.
//
// It was read with std::atoi inside main(), and main.cpp is Linux-only, so
// nothing had ever run it: on the machine this code is written on it did not
// even compile. What that hid is not a cosmetic bug. priority1 is the first
// field IEEE 1588's BMCA compares and lower wins, so a word where a number
// belonged became 0 -- the value that wins outright -- and `--priority1 300`
// truncated into 44 and won nearly as hard. Either way a typo in the systemd
// unit made this box the grandmaster of the whole segment without a word.
//
// Options.cpp exists so that this file can call it. It is the same split
// PtpWire.cpp already has: the half that is only numbers builds anywhere.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Options.h"

#include <sys/stat.h>
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

using namespace AES67::LinuxPtpd;

namespace {

/// parseCommandLine takes argv as the C runtime hands it over, so the words
/// have to be laid out the same way: writable, argv[0] first.
CommandLineResult parse(const std::vector<std::string>& words, CommandLine& out) {
    std::vector<std::string> owned;
    owned.reserve(words.size() + 1);
    owned.emplace_back("aes67-ptpd");
    for (const auto& word : words) owned.push_back(word);

    std::vector<char*> argv;
    argv.reserve(owned.size());
    for (auto& word : owned) argv.push_back(word.data());

    return parseCommandLine(static_cast<int>(argv.size()), argv.data(), out);
}

/// A folder of this run alone: what one that was killed has left, a pipe for
/// one, is not in the way of the next.
struct OwnFolder {
    OwnFolder() { REQUIRE(::mkdtemp(path.data()) != nullptr); }
    ~OwnFolder() {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
    OwnFolder(const OwnFolder&) = delete;
    OwnFolder& operator=(const OwnFolder&) = delete;

    std::string path = "TestOptions-XXXXXX";
};

} // namespace

TEST_CASE("An Empty Command Line Is The Documented Default") {
    CommandLine cli;
    REQUIRE(parse({}, cli) == CommandLineResult::Ok);

    // 128 is IEEE 1588's own default for both priorities, and what the usage
    // text promises. A daemon started with no arguments must not be a more
    // eager grandmaster than one started with the defaults spelled out.
    CHECK(cli.config.preset.priority1 == 128);
    CHECK(cli.config.priority2 == 128);
    CHECK(cli.config.currentUtcOffset == 37);
    CHECK(std::string(cli.config.preset.profile->name) == "aes67");
    CHECK(cli.config.interfaceName == "eth0");
    CHECK_FALSE(cli.config.verbose);
    CHECK_FALSE(cli.allowSoftwareTimestamps);
    CHECK_FALSE(cli.useReference);
    CHECK(cli.referenceChannel == 0);
    CHECK(cli.phcDevice.empty());
}

TEST_CASE("A Priority That Is Not A Number Does Not Become Zero") {
    CommandLine cli;

    // This is the whole reason the parsing moved out of main(): atoi answered
    // 0, 0 wins the BMCA outright, and nothing said anything.
    CHECK(parse({"--priority1", "onetwentyeight"}, cli) == CommandLineResult::Bad);
    CHECK(cli.config.preset.priority1 == 128);

    CHECK(parse({"--priority2", "high"}, cli) == CommandLineResult::Bad);
    CHECK(cli.config.priority2 == 128);
}

TEST_CASE("A Priority Outside One Octet Does Not Wrap Into One") {
    CommandLine cli;

    // 300 used to truncate to 44, which is a far better clock than the 128
    // that was meant, and wins against almost anything on the segment.
    CHECK(parse({"--priority1", "300"}, cli) == CommandLineResult::Bad);
    CHECK(cli.config.preset.priority1 == 128);

    CHECK(parse({"--priority1", "-1"}, cli) == CommandLineResult::Bad);
    CHECK(cli.config.preset.priority1 == 128);
}

TEST_CASE("The Two Ends Of The Octet Are Still Legal") {
    CommandLine cli;

    // 0 is a real answer -- "this clock wins, by configuration" -- and
    // refusing garbage must not have made it unreachable.
    REQUIRE(parse({"--priority1", "0", "--priority2", "255"}, cli) == CommandLineResult::Ok);
    CHECK(cli.config.preset.priority1 == 0);
    CHECK(cli.config.priority2 == 255);
}

TEST_CASE("A Trailing Unit Is Not Silently Dropped") {
    CommandLine cli;

    // atoi and stoi both stop at the first character that is not a digit and
    // report nothing, so "37s" was 37 and "0x80" was 0.
    CHECK(parse({"--utc-offset", "37s"}, cli) == CommandLineResult::Bad);
    CHECK(parse({"--priority1", "0x80"}, cli) == CommandLineResult::Bad);
}

TEST_CASE("The UTC Offset Is A Signed Sixteen-Bit Field") {
    CommandLine cli;

    // Negative is legal: it is a signed field, and the sign is the point.
    REQUIRE(parse({"--utc-offset", "-4"}, cli) == CommandLineResult::Ok);
    CHECK(cli.config.currentUtcOffset == -4);

    CHECK(parse({"--utc-offset", "40000"}, cli) == CommandLineResult::Bad);
}

TEST_CASE("A Flag Given As The Last Word Says A Value Is Missing") {
    CommandLine cli;

    CHECK(parse({"--interface"}, cli) == CommandLineResult::Bad);
    CHECK(parse({"--priority1"}, cli) == CommandLineResult::Bad);
    CHECK(parse({"--phc"}, cli) == CommandLineResult::Bad);

    // And the option before it was still read, rather than the whole line
    // being thrown away.
    CommandLine partial;
    CHECK(parse({"--interface", "eth1", "--priority1"}, partial) == CommandLineResult::Bad);
    CHECK(partial.config.interfaceName == "eth1");
}

TEST_CASE("An Option Nobody Has Heard Of Is Refused") {
    CommandLine cli;
    CHECK(parse({"--priority"}, cli) == CommandLineResult::Bad);
    CHECK(parse({"--priorityone", "128"}, cli) == CommandLineResult::Bad);
}

TEST_CASE("Asking For The Usage Is Not An Error") {
    CommandLine cli;
    CHECK(parse({"--help"}, cli) == CommandLineResult::UsagePrinted);
    CHECK(parse({"-h"}, cli) == CommandLineResult::UsagePrinted);
}

TEST_CASE("Naming A Reference Channel Turns The Reference On") {
    CommandLine cli;

    // --reference-channel without --reference used to imply it, and still
    // has to: asking for a channel of something that is off is not an
    // instruction anybody means.
    REQUIRE(parse({"--reference-channel", "3"}, cli) == CommandLineResult::Ok);
    CHECK(cli.useReference);
    CHECK(cli.referenceChannel == 3);
    CHECK(cli.referencePin == 0);

    CommandLine pin;
    REQUIRE(parse({"--reference-pin", "2"}, pin) == CommandLineResult::Ok);
    CHECK(pin.useReference);
    CHECK(pin.referencePin == 2);
}

TEST_CASE("The Wait For A Transmit Timestamp Has Bounds") {
    CommandLine cli;
    CHECK(cli.config.txTimeoutMs == 200);
    REQUIRE(parse({"--tx-timeout-ms", "50"}, cli) == CommandLineResult::Ok);
    CHECK(cli.config.txTimeoutMs == 50);
    CHECK(parse({"--tx-timeout-ms", "0"}, cli) == CommandLineResult::Bad);
    CHECK(parse({"--tx-timeout-ms", "1001"}, cli) == CommandLineResult::Bad);
}

TEST_CASE("The Latencies Are Nanoseconds And Not Mixed Up") {
    CommandLine cli;
    CHECK(cli.config.ingressLatencyNs == 0);
    CHECK(cli.config.egressLatencyNs == 0);
    REQUIRE(parse({"--ingress-latency", "265", "--egress-latency", "-7"}, cli) ==
            CommandLineResult::Ok);
    CHECK(cli.config.ingressLatencyNs == 265);
    CHECK(cli.config.egressLatencyNs == -7);
    CHECK(parse({"--ingress-latency", "1000001"}, cli) == CommandLineResult::Bad);
    CHECK(parse({"--egress-latency", "2us"}, cli) == CommandLineResult::Bad);
}

TEST_CASE("A Preset Is Four Numbers") {
    struct Expected {
        const char* name;
        const char* profile;
        int priority1;
        int64_t window;
    };
    for (const Expected& e : {Expected{"default", "aes67", 128, 100},
                              Expected{"conservative", "default1588", 128, 100},
                              Expected{"tight", "aes67-tight", 128, 50},
                              Expected{"standby", "aes67", 200, 100}}) {
        CommandLine cli;
        INFO(e.name);
        REQUIRE(parse({"--preset", e.name}, cli) == CommandLineResult::Ok);
        CHECK(std::string(cli.config.preset.name) == e.name);
        CHECK(std::string(cli.config.preset.profile->name) == e.profile);
        CHECK(cli.config.preset.priority1 == e.priority1);
        CHECK(cli.config.preset.lockWindowNs == e.window);
    }
    CommandLine cli;
    CHECK(parse({"--preset", "Tight"}, cli) == CommandLineResult::Bad);
    CHECK(parse({"--lock-window", "9"}, cli) == CommandLineResult::Bad);
}

TEST_CASE("What Is Given One By One Wins Over The Preset, Wherever It Stands") {
    for (const bool first : {true, false}) {
        CommandLine cli;
        std::vector<std::string> words{"--priority1", "7", "--lock-window", "80"};
        words.insert(first ? words.begin() : words.end(), {"--preset", "standby"});
        REQUIRE(parse(words, cli) == CommandLineResult::Ok);
        CHECK(cli.config.preset.priority1 == 7);
        CHECK(cli.config.preset.lockWindowNs == 80);
        CHECK(std::string(cli.config.preset.profile->name) == "aes67");
    }
}

TEST_CASE("The Preset File Is Read Every Time") {
    const std::string path = "TestOptions-preset.tmp";
    const auto write = [&](const char* text) { std::ofstream(path) << text; };
    CommandLine cli;
    std::string error;
    REQUIRE(parse({"--preset", "standby", "--preset-file", path, "--lock-window", "80"}, cli) ==
            CommandLineResult::Ok);

    // None yet: the command line's.
    std::remove(path.c_str());
    REQUIRE(choosePreset(cli, error));
    CHECK(std::string(cli.config.preset.name) == "standby");

    write("tight\n");
    REQUIRE(choosePreset(cli, error));
    CHECK(std::string(cli.config.preset.name) == "tight");
    CHECK(std::string(cli.config.preset.profile->name) == "aes67-tight");
    CHECK(cli.config.preset.priority1 == 128);
    CHECK(cli.config.preset.lockWindowNs == 80);

    for (const char* wrong : {"tighter\n", "gptp", "tight;reboot",
                              "a very long line that is no preset but somebody's shopping list"}) {
        write(wrong);
        CHECK_FALSE(choosePreset(cli, error));
        CHECK(std::string(cli.config.preset.name) == "tight");
    }

    for (const char* empty : {"", "\n"}) {
        write("tight");
        REQUIRE(choosePreset(cli, error));
        write(empty);
        REQUIRE(choosePreset(cli, error));
        CHECK(std::string(cli.config.preset.name) == "standby");
    }
    std::remove(path.c_str());
}

TEST_CASE("A Preset File That Cannot Be Read Is Not One That Is Missing") {
    // A standby that took it for one would run with the priority of the first
    // box, and take the network from it.
    const OwnFolder folder;
    const std::string path = folder.path + "/preset";
    std::ofstream(path) << "standby\n";
    CommandLine cli;
    std::string error;
    REQUIRE(parse({"--preset-file", path}, cli) == CommandLineResult::Ok);
    REQUIRE(choosePreset(cli, error));
    REQUIRE(cli.config.preset.priority1 == 200);

    const auto refused = [&](const char* what) {
        INFO(what);
        error.clear();
        CHECK_FALSE(choosePreset(cli, error));
        CHECK(error.find(path) != std::string::npos);
        CHECK(cli.config.preset.priority1 == 200);
    };
    // Root reads any file, unless it has given that up as the service does.
    if (::geteuid() != 0) {
        REQUIRE(::chmod(path.c_str(), 0) == 0);
        refused("no permission");
    }
    REQUIRE(std::remove(path.c_str()) == 0);
    REQUIRE(::mkfifo(path.c_str(), 0600) == 0);
    refused("a pipe that nobody writes to");
    REQUIRE(std::remove(path.c_str()) == 0);
    REQUIRE(::mkdir(path.c_str(), 0700) == 0);
    refused("a folder");
    REQUIRE(::rmdir(path.c_str()) == 0);
    REQUIRE(::symlink("preset", path.c_str()) == 0);
    refused("a link to itself");
}

TEST_CASE("A Profile Is Refused At The Command Line") {
    CommandLine cli;
    CHECK(parse({"--profile", "aes68"}, cli) == CommandLineResult::Bad);
    // It measures the peer delay, and the port answers end-to-end only.
    CHECK(parse({"--profile", "gptp"}, cli) == CommandLineResult::Bad);
    CHECK(std::string(cli.config.preset.profile->name) == "aes67");

    REQUIRE(parse({"--profile", "default1588", "--preset", "tight"}, cli) ==
            CommandLineResult::Ok);
    CHECK(std::string(cli.config.preset.profile->name) == "default1588");
    CHECK(std::string(cli.config.preset.name) == "tight");
}

TEST_CASE("Everything The Usage Text Lists Is Accepted Together") {
    CommandLine cli;

    REQUIRE(parse({"--interface", "eth1",
                   "--profile", "aes67-tight",
                   "--priority1", "10",
                   "--priority2", "20",
                   "--utc-offset", "37",
                   "--phc", "/dev/ptp0",
                   "--reference",
                   "--reference-channel", "1",
                   "--allow-software-timestamps",
                   "--verbose"}, cli) == CommandLineResult::Ok);

    CHECK(cli.config.interfaceName == "eth1");
    CHECK(std::string(cli.config.preset.profile->name) == "aes67-tight");
    CHECK(cli.config.preset.priority1 == 10);
    CHECK(cli.config.priority2 == 20);
    CHECK(cli.config.currentUtcOffset == 37);
    CHECK(cli.phcDevice == "/dev/ptp0");
    CHECK(cli.useReference);
    CHECK(cli.referenceChannel == 1);
    CHECK(cli.allowSoftwareTimestamps);
    CHECK(cli.config.verbose);
}
