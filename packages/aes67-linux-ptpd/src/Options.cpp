#include "Options.h"

#include "Shared/ToolOptions.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

namespace AES67::LinuxPtpd {
namespace {

void applyPreset(CommandLine& cli, const Preset& preset) {
    cli.config.preset = {preset.name, cli.profile != nullptr ? cli.profile : preset.profile,
                         cli.priority1.value_or(preset.priority1),
                         cli.lockWindowNs.value_or(preset.lockWindowNs)};
}

/// The first word of the preset file, or nothing if there is no such file or
/// no word in it. False for a file that is there and cannot be read.
bool readPresetName(const std::string& path, std::string& name, std::string& error) {
    // Without waiting for the other end of a pipe: the clock would wait too.
    const int fd = ::open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) return true;
        error = path + ": " + std::strerror(errno);
        return false;
    }
    // No more of it than a name can be: it is somebody else's file.
    char text[64];
    struct stat found {};
    const bool isFile = ::fstat(fd, &found) == 0 && S_ISREG(found.st_mode);
    const ssize_t length = isFile ? ::read(fd, text, sizeof(text)) : -1;
    if (length < 0) error = path + ": " + (isFile ? std::strerror(errno) : "it is not a file");
    ::close(fd);
    if (length < 0) return false;

    const std::string start(text, static_cast<size_t>(length));
    const char* const space = " \t\r\n";
    const size_t first = start.find_first_not_of(space);
    if (first != std::string::npos) {
        name = start.substr(first, start.find_first_of(space, first) - first);
    }
    return true;
}

/// The profiles this daemon can serve, by name.
const PtpProfile* servedProfile(const char* name) {
    const PtpProfile* profile = ptpProfileByName(name);
    const char* const why = profile == nullptr ? "there is none of that name" : whyNotServed(*profile);
    if (why == nullptr) return profile;
    std::fprintf(stderr, "--profile %s: %s\n", name, why);
    return nullptr;
}

}  // namespace

bool choosePreset(CommandLine& cli, std::string& error) {
    std::string name;
    if (!cli.presetFile.empty() && !readPresetName(cli.presetFile, name, error)) return false;
    const Preset* preset = presetByName(name.empty() ? cli.presetName : name);
    if (preset == nullptr) {
        error = cli.presetFile + " names a preset that there is not";
        return false;
    }
    applyPreset(cli, *preset);
    return true;
}

void usage() {
    std::fprintf(stderr,
                 "usage: aes67-ptpd [--interface NAME] [--preset NAME] [--preset-file PATH]\n"
                 "                  [--profile NAME] [--lock-window NS]\n"
                 "                  [--priority1 N] [--priority2 N] [--utc-offset N]\n"
                 "                  [--phc /dev/ptpN] [--reference]\n"
                 "                  [--reference-channel N] [--reference-pin N]\n"
                 "                  [--tx-timeout-ms N]\n"
                 "                  [--ingress-latency NS] [--egress-latency NS]\n"
                 "                  [--status-file PATH]\n"
                 "                  [--allow-software-timestamps] [--verbose]\n"
                 "\n"
                 "presets, by name (SIGHUP reads the preset file again):\n");
    for (const Preset& preset : kPresets) {
        std::fprintf(stderr, "  %-13s profile %s, priority1 %u, lock window %lld ns\n", preset.name,
                     preset.profile->name, static_cast<unsigned>(preset.priority1),
                     static_cast<long long>(preset.lockWindowNs));
    }
    std::fprintf(stderr, "profiles (packages/aes67-profiles holds the numbers):\n");
    for (const PtpProfile* profile : kPtpProfiles) {
        if (whyNotServed(*profile) == nullptr) std::fprintf(stderr, "  %s\n", profile->name);
    }
}

CommandLineResult parseCommandLine(int argc, char** argv, CommandLine& out) {
    const char* value = nullptr;
    long long number = 0;

    // Both print usage() on failure, so that no option below has to.
    auto need = [&](int count, char** words, int& i) {
        value = ToolOptions::value(count, words, i);
        if (value == nullptr) usage();
        return value != nullptr;
    };
    auto needInt = [&](int count, char** words, int& i, long long lo, long long hi) {
        const bool ok = ToolOptions::integerOption(count, words, i, lo, hi, number);
        if (!ok) usage();
        return ok;
    };

    for (int i = 1; i < argc; ++i) {
        const std::string option = argv[i];

        if (option == "--help" || option == "-h") {
            usage();
            return CommandLineResult::UsagePrinted;
        } else if (option == "--allow-software-timestamps") {
            out.allowSoftwareTimestamps = true;
        } else if (option == "--verbose" || option == "-v") {
            out.config.verbose = true;
        } else if (option == "--reference") {
            out.useReference = true;
        } else if (option == "--reference-channel") {
            if (!needInt(argc, argv, i, 0, 4294967295LL)) return CommandLineResult::Bad;
            out.useReference = true;
            out.referenceChannel = static_cast<unsigned int>(number);
        } else if (option == "--reference-pin") {
            if (!needInt(argc, argv, i, 0, 4294967295LL)) return CommandLineResult::Bad;
            out.useReference = true;
            out.referencePin = static_cast<unsigned int>(number);
        } else if (option == "--tx-timeout-ms") {
            if (!needInt(argc, argv, i, 1, 1000)) return CommandLineResult::Bad;
            out.config.txTimeoutMs = static_cast<int>(number);
        } else if (option == "--ingress-latency") {
            if (!needInt(argc, argv, i, -1000000, 1000000)) return CommandLineResult::Bad;
            out.config.ingressLatencyNs = number;
        } else if (option == "--egress-latency") {
            if (!needInt(argc, argv, i, -1000000, 1000000)) return CommandLineResult::Bad;
            out.config.egressLatencyNs = number;
        } else if (option == "--interface") {
            if (!need(argc, argv, i)) return CommandLineResult::Bad;
            out.config.interfaceName = value;
        } else if (option == "--profile") {
            if (!need(argc, argv, i)) return CommandLineResult::Bad;
            out.profile = servedProfile(value);
            if (out.profile == nullptr) {
                usage();
                return CommandLineResult::Bad;
            }
        } else if (option == "--preset") {
            if (!need(argc, argv, i)) return CommandLineResult::Bad;
            if (presetByName(value) == nullptr) {
                std::fprintf(stderr, "--preset: there is none called %s\n", value);
                usage();
                return CommandLineResult::Bad;
            }
            out.presetName = value;
        } else if (option == "--preset-file") {
            if (!need(argc, argv, i)) return CommandLineResult::Bad;
            out.presetFile = value;
        } else if (option == "--status-file") {
            if (!need(argc, argv, i)) return CommandLineResult::Bad;
            out.statusFile = value;
        } else if (option == "--lock-window") {
            if (!needInt(argc, argv, i, 10, 1000)) return CommandLineResult::Bad;
            out.lockWindowNs = number;
        } else if (option == "--priority1") {
            // IEEE 1588 §8.2.1.3: one octet, and the first field of the BMCA
            // comparison. Lower wins, so a value that wrapped into this range
            // is a box that quietly took over the segment.
            if (!needInt(argc, argv, i, 0, 255)) return CommandLineResult::Bad;
            out.priority1 = static_cast<uint8_t>(number);
        } else if (option == "--priority2") {
            if (!needInt(argc, argv, i, 0, 255)) return CommandLineResult::Bad;
            out.config.priority2 = static_cast<uint8_t>(number);
        } else if (option == "--utc-offset") {
            // currentUtcOffset is a signed 16-bit field on the wire.
            if (!needInt(argc, argv, i, -32768, 32767)) return CommandLineResult::Bad;
            out.config.currentUtcOffset = static_cast<int16_t>(number);
        } else if (option == "--phc") {
            if (!need(argc, argv, i)) return CommandLineResult::Bad;
            out.phcDevice = value;
        } else {
            ToolOptions::unknownOption(option.c_str());
            usage();
            return CommandLineResult::Bad;
        }
    }
    applyPreset(out, *presetByName(out.presetName));
    return CommandLineResult::Ok;
}

}  // namespace AES67::LinuxPtpd
