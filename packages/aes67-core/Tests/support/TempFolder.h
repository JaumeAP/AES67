//
// TempFolder.h
// AES67 core - test support
// An empty folder that goes with the test. The process id is in its name: two
// runs at once, of two builds say, do not remove each other's.
//
#pragma once

#include <unistd.h>

#include <filesystem>
#include <string>
#include <system_error>

namespace AES67::TestSupport {

class TempFolder {
public:
    explicit TempFolder(const std::string& name)
        : path_(std::filesystem::temp_directory_path() /
                ("aes67-test-" + name + "-" + std::to_string(::getpid()))) {
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
    }
    ~TempFolder() {
        std::error_code ignored;
        std::filesystem::permissions(path_, std::filesystem::perms::owner_all, ignored);
        std::filesystem::remove_all(path_, ignored);
    }
    TempFolder(const TempFolder&) = delete;
    TempFolder& operator=(const TempFolder&) = delete;

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

} // namespace AES67::TestSupport
