//
// ConfigFile.h
// AES67 macOS Driver - test support
// A streams.json of a test's own, for as long as the test lasts.
//
#pragma once

#include "support/TempFolder.h"

#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>

namespace AES67::TestSupport {

class ConfigFile {
public:
    explicit ConfigFile(const std::string& name)
        : folder_("config-" + name), path_((folder_.path() / "streams.json").string()) {
        // The file has to be there before anybody looks for it. While it is
        // not, StreamConfigManager passes over AES67_CONFIG_PATH to a file it
        // finds in the home directory, and a test would write over that one.
        write("");
        setenv("AES67_CONFIG_PATH", path_.c_str(), 1);
    }
    ~ConfigFile() { unsetenv("AES67_CONFIG_PATH"); }
    ConfigFile(const ConfigFile&) = delete;
    ConfigFile& operator=(const ConfigFile&) = delete;

    std::string text() const {
        std::ifstream file(path_);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }
    void write(const std::string& text) const { std::ofstream(path_) << text; }

private:
    TempFolder folder_;
    std::string path_;
};

} // namespace AES67::TestSupport
