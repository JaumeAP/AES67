//
// CapturedStderr.h
// AES67 Linux PTP daemon
//
// For a test of what goes to the log. Include doctest.h before this.
//
#pragma once

#include <cstdio>
#include <string>
#include <unistd.h>

namespace AES67::LinuxPtpd::Tests {

/// What goes to stderr while it lives. A check that fails meanwhile is still
/// reported: doctest writes to stdout.
class CapturedStderr {
public:
    CapturedStderr() : file_(std::tmpfile()), before_(dup(STDERR_FILENO)) {
        REQUIRE(file_ != nullptr);
        std::fflush(stderr);
        dup2(fileno(file_), STDERR_FILENO);
    }
    ~CapturedStderr() {
        std::fflush(stderr);
        dup2(before_, STDERR_FILENO);
        close(before_);
        std::fclose(file_);
    }
    CapturedStderr(const CapturedStderr&) = delete;
    CapturedStderr& operator=(const CapturedStderr&) = delete;

    /// How many times `text` has been written.
    int count(const std::string& text) const {
        std::fflush(stderr);
        std::string all(65536, '\0');
        const ssize_t length = pread(fileno(file_), all.data(), all.size(), 0);
        all.resize(length > 0 ? static_cast<size_t>(length) : 0);
        int found = 0;
        for (size_t at = all.find(text); at != std::string::npos; at = all.find(text, at + 1)) {
            ++found;
        }
        return found;
    }

private:
    std::FILE* file_;
    int before_;
};

}  // namespace AES67::LinuxPtpd::Tests
