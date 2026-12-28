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

StoredText TextFile::read() const {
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
    ::unlink(fresh.c_str());
    std::FILE* const file = std::fopen(fresh.c_str(), "wbx");
    if (file == nullptr) {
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
    return true;
}

} // namespace AES67
