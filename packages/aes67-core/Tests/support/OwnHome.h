//
// OwnHome.h
// AES67 core - test support
// A home folder of its own, for as long as it lives. What saves its settings
// there may not do that over those of whoever runs the tests.
//
#pragma once

#include "support/TempFolder.h"

#include <cstdlib>
#include <filesystem>
#include <optional>
#include <string>

namespace AES67::TestSupport {

class OwnHome {
public:
    explicit OwnHome(const std::string& name) : home_("home-" + name) {
        if (const char* before = std::getenv("HOME")) before_ = before;
        std::filesystem::create_directories(settings());
        ::setenv("HOME", home_.path().c_str(), 1);
    }
    ~OwnHome() {
        if (before_) ::setenv("HOME", before_->c_str(), 1);
        else ::unsetenv("HOME");
    }
    OwnHome(const OwnHome&) = delete;
    OwnHome& operator=(const OwnHome&) = delete;

    std::filesystem::path settings() const {
        return home_.path() / "Library/Application Support/AES67Driver";
    }
    std::string streamsPath() const { return (settings() / "streams.json").string(); }

private:
    TempFolder home_;
    std::optional<std::string> before_;
};

} // namespace AES67::TestSupport
