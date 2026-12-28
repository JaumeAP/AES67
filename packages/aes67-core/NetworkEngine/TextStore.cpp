//
// TextStore.cpp
// AES67 core
//
#include "NetworkEngine/TextStore.h"

#include "Driver/DebugLog.h"
#include "Profiles/ConfigPaths.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sys/stat.h>
#include <unistd.h>

namespace AES67 {

namespace {

namespace fs = std::filesystem;

/// The file at the end of the links, there or not. Nothing when they go round
/// in a circle.
fs::path linkTarget(fs::path path) {
    for (int links = 0; links < 32; ++links) {
        std::error_code ec;
        if (!fs::is_symlink(path, ec)) return path;
        const fs::path next = fs::read_symlink(path, ec);
        if (ec) return {};
        path = next.is_absolute() ? next : path.parent_path() / next;
    }
    return {};
}

/// Writes all of it and has it on the disk. Says no to what fclose() reports
/// too, which is where some file systems say that there was no room.
bool writeAndClose(std::FILE* file, const std::string& text) {
    const bool good = std::fwrite(text.data(), 1, text.size(), file) == text.size() &&
                      std::fflush(file) == 0 && ::fsync(::fileno(file)) == 0;
    const int error = errno;
    if (std::fclose(file) != 0) return false;
    errno = error;
    return good;
}

} // namespace

/// Writes over the file itself, for a folder that takes no new one. When there
/// is no room, what was there goes back if it can.
bool TextFile::writeInPlace(const std::string& target, const std::string& text) {
    if (::access(target.c_str(), R_OK | W_OK) != 0) {
        AES67_LOGF("TextFile: cannot write %s nor next to it: %s", target.c_str(),
                   std::strerror(errno));
        return false;
    }
    const StoredText before = read();
    if (before.status != StoredText::Status::Read) {
        AES67_LOGF("TextFile: %s not written over: what it has cannot be read", target.c_str());
        return false;
    }
    // One that is there already is from a write that was cut short: this text,
    // and the only place that has it whole.
    if (!beforePath_.empty() && !textBefore() &&
        !TextFile(beforePath_).write(path_ + "\n" + before.text)) {
        AES67_LOGF("TextFile: a crash can cut %s short now: no copy of it could be made",
                   target.c_str());
    }

    const auto put = [&target](const std::string& what) {
        std::FILE* const file = std::fopen(target.c_str(), "wb");
        return file != nullptr && writeAndClose(file, what) && TextFile(target).read().text == what;
    };
    if (put(text)) {
        AES67_LOGF("TextFile: %s written over, not replaced in one step: its folder takes no new file",
                   target.c_str());
        return dropTextBefore();
    }
    const std::string why = std::strerror(errno);
    const bool back = put(before.text) && dropTextBefore();
    AES67_LOGF("TextFile: %s not written, and %s: %s", target.c_str(),
               back           ? "left as it was"
               : textBefore() ? "what it had is kept apart"
                              : "what it had may be lost",
               why.c_str());
    return false;
}

std::optional<std::string> TextFile::textBefore() const {
    if (beforePath_.empty()) return std::nullopt;
    const StoredText kept = TextFile(beforePath_).read();
    // The first line says whose it is: other files may have the same place.
    const std::string mine = path_ + "\n";
    if (kept.status != StoredText::Status::Read || kept.text.rfind(mine, 0) != 0) {
        return std::nullopt;
    }
    return kept.text.substr(mine.size());
}

bool TextFile::dropTextBefore() {
    if (!textBefore() || ::unlink(beforePath_.c_str()) == 0) return true;
    AES67_LOGF("TextFile: %s cannot be removed, and counts for more than %s: %s",
               beforePath_.c_str(), path_.c_str(), std::strerror(errno));
    return false;
}

StoredText TextFile::read() const {
    if (std::optional<std::string> before = textBefore()) {
        return {StoredText::Status::Read, std::move(*before)};
    }
    // The link and not what it points at, and "cannot tell" is not "no": both
    // would have somebody write over a text that is there.
    std::error_code ignored;
    if (fs::symlink_status(path_, ignored).type() == fs::file_type::not_found) {
        return {StoredText::Status::Nothing, ""};
    }
    std::ifstream file(path_, std::ios::binary);
    if (!file.is_open()) return {StoredText::Status::Unreadable, ""};
    std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
    if (file.bad()) return {StoredText::Status::Unreadable, ""};
    return {StoredText::Status::Read, std::move(text)};
}

bool TextFile::write(const std::string& text) {
    const std::string target = linkTarget(path_).string();
    if (target.empty() || !ensureParentDirectory(target, "TextFile")) {
        AES67_LOGF("TextFile: no folder for %s", path_.c_str());
        return false;
    }

    // In the same folder, or it could not take the other's place in one step.
    // One that a crash left behind is in the way.
    const std::string fresh = target + ".tmp";
    const bool inTheWay = ::unlink(fresh.c_str()) != 0 && errno != ENOENT;
    std::FILE* const file = inTheWay ? nullptr : std::fopen(fresh.c_str(), "wbx");
    if (file == nullptr) {
        if (errno == EACCES || errno == EPERM) return writeInPlace(target, text);
        AES67_LOGF("TextFile: cannot make %s: %s", fresh.c_str(), std::strerror(errno));
        return false;
    }
    // Whoever could read the old one can read the new one.
    struct stat before{};
    if (::stat(target.c_str(), &before) == 0) ::fchmod(::fileno(file), before.st_mode & 0777);

    const bool written = writeAndClose(file, text);
    if (!written || TextFile(fresh).read().text != text ||
        ::rename(fresh.c_str(), target.c_str()) != 0) {
        AES67_LOGF("TextFile: %s not written, and left as it was: %s", target.c_str(),
                   std::strerror(errno));
        ::unlink(fresh.c_str());
        return false;
    }

    // The new name is on the disk once the folder is. The text is safe either
    // way, the old one or the new.
    const std::string folder = fs::path(target).parent_path().string();
    if (std::FILE* const opened = std::fopen(folder.empty() ? "." : folder.c_str(), "r")) {
        ::fsync(::fileno(opened));
        std::fclose(opened);
    }
    return dropTextBefore();
}

} // namespace AES67
