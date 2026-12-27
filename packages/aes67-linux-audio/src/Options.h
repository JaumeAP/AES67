//
// Options.h
// AES67 Linux audio
//
// The command line. Apart from main.cpp, which is Linux only, so that a test
// can call it.
//
#pragma once

#include <string>

namespace AES67::LinuxAudio {

struct Options {
    std::string configPath{"/etc/aes67/aes67-audiod.json"};
    bool checkOnly{false};
    bool help{false};
};

/// What --help prints.
std::string usage();

/// False, and why in `error`, for anything it does not know.
bool parseOptions(int argc, const char* const* argv, Options& options, std::string& error);

}  // namespace AES67::LinuxAudio
