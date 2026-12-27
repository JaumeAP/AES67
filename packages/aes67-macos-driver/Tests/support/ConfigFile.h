//
// ConfigFile.h
// AES67 macOS Driver - test support
// A streams.json of a test's own, for as long as the test lasts.
//
#pragma once

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace AES67::TestSupport {

class ConfigFile {
public:
    explicit ConfigFile(const std::string& name)
        : directory_("/tmp/aes67-test-" + name), path_(directory_ + "/streams.json") {
        std::filesystem::remove_all(directory_);
        std::filesystem::create_directories(directory_);
        // The file has to be there before anybody looks for it. While it is
        // not, StreamConfigManager passes over AES67_CONFIG_PATH to a file it
        // finds in the home directory, and a test would write over that one.
        write("");
        setenv("AES67_CONFIG_PATH", path_.c_str(), 1);
    }
    ~ConfigFile() {
        unsetenv("AES67_CONFIG_PATH");
        std::error_code ignored;
        std::filesystem::remove_all(directory_, ignored);
    }
    ConfigFile(const ConfigFile&) = delete;
    ConfigFile& operator=(const ConfigFile&) = delete;

    std::string text() const {
        std::ifstream file(path_);
        return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    }
    void write(const std::string& text) const { std::ofstream(path_) << text; }

private:
    std::string directory_;
    std::string path_;
};

} // namespace AES67::TestSupport
