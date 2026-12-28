#include "Options.h"

#include "Presets.h"
#include "Shared/ToolOptions.h"

#include <cstdio>
#include <fstream>
#include <iomanip>
#include <string>

namespace AES67::LinuxPtpd {
namespace {

void applyPreset(CommandLine& cli, const Preset& preset) {
    cli.config.presetName = preset.name;
    cli.config.profileName = cli.profileName.value_or(preset.profile->name);
    cli.config.priority1 = cli.priority1.value_or(preset.priority1);
    cli.config.lockWindowNs = cli.lockWindowNs.value_or(preset.lockWindowNs);
}

}  // namespace

bool choosePreset(CommandLine& cli, std::string& error) {
    std::string name;
    if (!cli.presetFile.empty()) {
        // No more of it than a name can be: it is somebody else's file.
        std::ifstream(cli.presetFile) >> std::setw(32) >> name;
    }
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
                 "presets:  default, conservative, tight, standby\n"
                 "          (SIGHUP reads the preset file again)\n"
                 "profiles: aes67, aes67-tight, default1588\n"
                 "          (packages/aes67-profiles holds the numbers)\n");
}

CommandLineResult parseCommandLine(int argc, char** argv, CommandLine& out) {
    const char* value = nullptr;
    long long number = 0;

    // Both print usage() on failure, so the seven call sites below do not
    // have to: each used to paste it by hand next to its own return, which is
    // fifteen places a change to what a refusal does would have to reach.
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
            // Which names are legal is the shared profile table's answer,
            // given when the grandmaster starts and fails with the list in
            // hand; repeating it here would be a second copy to keep.
            if (!need(argc, argv, i)) return CommandLineResult::Bad;
            out.profileName = value;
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
