#include <algorithm>
#include <cmath>
#include "PTPMasterSettings.h"
#include "NetworkEngine/JsonEscape.h"
#include "NetworkEngine/JsonFields.h"
#include "Profiles/ConfigPaths.h"
#include "../../Driver/DebugLog.h"

#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>

namespace AES67 {

namespace {

/// Whether something is at `path` that is not a regular file: a directory, or a
/// symlink whose target is missing. Such an entry holds no readable settings.
bool isNonRegularEntry(const std::string& path) {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    return !ec && status.type() != std::filesystem::file_type::not_found &&
           !std::filesystem::is_regular_file(path, ec);
}

}  // namespace

PTPMasterSettingsManager::PTPMasterSettingsManager() {
    std::string existing = findExistingConfig();
    // A regular file is preferred. Failing that, the first non-regular entry on
    // the search path is the file, so load() reads it as off instead of falling
    // back to the defaults, PTP on.
    if (existing.empty()) {
        for (const auto& path : getConfigSearchPaths()) {
            if (isNonRegularEntry(path)) {
                existing = path;
                break;
            }
        }
    }
    if (!existing.empty()) {
        configPath_ = existing;
    } else {
        // Not the system-wide path unconditionally: coreaudiod runs as
        // _coreaudiod and cannot create it, and neither can a tool or a
        // test. The first of the same search paths this process could
        // actually write -- the system one when it is already there, so an
        // installed driver keeps its settings where it kept them. See
        // StreamConfigManager's constructor, fixed the same way for the
        // same reason.
        configPath_ = firstWritableConfigPath("AES67_PTP_MASTER_CONFIG_PATH",
                                              kDefaultConfigFile,
                                              /*systemBeforeHome=*/true);
    }
}

PTPMasterSettingsManager::~PTPMasterSettingsManager() = default;

const std::string& PTPMasterSettingsManager::getConfigPath() const { return configPath_; }

std::vector<std::string> PTPMasterSettingsManager::getConfigSearchPaths() {
    return configSearchPaths("AES67_PTP_MASTER_CONFIG_PATH", kDefaultConfigFile);
}

std::string PTPMasterSettingsManager::findExistingConfig() {
    return AES67::findExistingConfig("AES67_PTP_MASTER_CONFIG_PATH", kDefaultConfigFile);
}

bool PTPMasterSettingsManager::ensureConfigDirectoryExists() {
    return ensureParentDirectory(configPath_, "PTPMasterSettingsManager");
}

namespace {

// Tiny hand-rolled extraction for this file's two known string fields —
// full generic JSON parsing (as StreamConfig.cpp needs, for an array of
// stream objects) is overkill for one flat object with two keys.

/// An integer field, without exceptions: this parses a file the app wrote
/// and a person may have edited by hand, and std::stoi throws on anything
/// that is not a number.


} // namespace

namespace {

/// One log-interval field, read from either of the two keys a settings file
/// may carry it under.
///
/// The millisecond key is read first, so that the exponent key wins when a
/// file has both: a file written by this driver carries both, and one
/// written by an older build or by ManagerApp carries only the
/// milliseconds. Reading the old key is what keeps a settings file that
/// predates the exponent from silently reverting to the default.
///
/// The result is clamped to -9..21, the range Profiles/PtpIntervals.h
/// treats as an interval to follow, not merely to what fits in int8_t. Two
/// reasons, and the first is not cosmetic: narrowing a raw JSON int straight
/// to int8_t is implementation-defined before C++20 and wraps under C++20's
/// own rule, so "logSyncInterval": 200 became -56 rather than being
/// refused. -56 is outside -9..21, and ptpLogIntervalToNanoseconds already
/// answers 0 for that -- which is a period of zero, pinning PTPMaster's
/// transmit loop at "now" forever: a busy loop flooding the segment with
/// Sync and Follow_Up at real-time priority. Clamping only to int8_t's own
/// range stops the wraparound but not this: -56 fits in an int8_t perfectly
/// well. Clamping to the domain the conversion actually honours stops both
/// at once, for a value that wrapped and for one that did not.
///
/// This was two copies of the same nine lines, one per field, before it was
/// a function -- the same shape this codebase had already paid for once
/// with JsonFields.h's own hand-written regex.
int8_t migrateLogInterval(const std::string& json, const char* msKey, const char* logKey,
                         int8_t current) {
    if (auto v = extractIntField(json, msKey)) {
        current = msToLogInterval(*v);
    }
    if (auto v = extractIntField(json, logKey)) {
        current = static_cast<int8_t>(std::clamp(*v, -9, 21));
    }
    return current;
}

} // namespace

PTPMasterSettings withPTPEnabledDefault(PTPMasterSettings settings, bool forcedMaster) {
    // A grandmaster that starts by itself on a new installation is a choice
    // the installation has not made, so a forced master starts with PTP off
    // until the file names it.
    if (forcedMaster && !settings.ptpEnabledSaved) settings.ptpEnabled = false;
    return settings;
}

PTPMasterSettings PTPMasterSettingsManager::load() {
    PTPMasterSettings settings; // defaults: masterCapable=false, i.e. old slave-only behavior

    // A non-regular entry at the path counts as off, as an unreadable file does below.
    if (isNonRegularEntry(configPath_)) {
        settings.ptpEnabled = false;
        return settings;
    }

    std::ifstream file(configPath_);
    if (!file.is_open()) {
        // Only a missing file gets the defaults, PTP on. A file that exists
        // but cannot be read keeps a saved "ptpEnabled": false out of reach,
        // so the clock stays off rather than starting over a choice the file
        // still holds.
        std::error_code ec;
        const bool missing = !std::filesystem::exists(configPath_, ec) && !ec;
        if (!missing) settings.ptpEnabled = false;
        return settings;
    }

    std::stringstream buffer;
    buffer << file.rdbuf();
    const std::string json = buffer.str();

    if (auto v = extractBoolField(json, "masterCapable")) settings.masterCapable = *v;
    if (auto v = extractBoolField(json, "ptpEnabled")) {
        settings.ptpEnabled = *v;
        settings.ptpEnabledSaved = true;
    }
    if (auto v = extractBoolField(json, "requireLock")) settings.requireLock = *v;
    if (auto v = extractStringField(json, "clockSourceKind")) settings.clockSourceKind = *v;
    if (auto v = extractStringField(json, "lockToDeviceUID")) settings.lockToDeviceUID = *v;
    if (auto v = extractIntField(json, "priority1")) settings.priority1 = *v;
    if (auto v = extractIntField(json, "priority2")) settings.priority2 = *v;
    if (auto v = extractIntField(json, "clockClass")) settings.clockClass = *v;
    if (auto v = extractIntField(json, "clockAccuracy")) settings.clockAccuracy = *v;
    settings.logSyncInterval = migrateLogInterval(json, "syncIntervalMs", "logSyncInterval",
                                                  settings.logSyncInterval);
    settings.logAnnounceInterval = migrateLogInterval(json, "announceIntervalMs", "logAnnounceInterval",
                                                      settings.logAnnounceInterval);
    if (auto v = extractIntField(json, "delayReqIntervalMs")) settings.delayReqIntervalMs = *v;
    if (auto v = extractStringField(json, "delayMechanism")) settings.delayMechanism = *v;
    if (auto v = extractIntField(json, "dscp")) settings.dscp = *v;

    AES67_LOGF("PTPMasterSettingsManager: Loaded from %s (masterCapable=%s, clockSourceKind=%s)",
               configPath_.c_str(), settings.masterCapable ? "true" : "false",
               settings.clockSourceKind.c_str());
    return settings;
}

bool PTPMasterSettingsManager::save(const PTPMasterSettings& settings) {
    if (!ensureConfigDirectoryExists()) {
        AES67_LOG("PTPMasterSettingsManager: Failed to create config directory");
        return false;
    }

    std::ostringstream json;
    json << "{\n";
    json << "  \"version\": \"1.0\",\n";
    json << "  \"masterCapable\": " << (settings.masterCapable ? "true" : "false") << ",\n";
    json << "  \"ptpEnabled\": " << (settings.ptpEnabled ? "true" : "false") << ",\n";
    json << "  \"requireLock\": " << (settings.requireLock ? "true" : "false") << ",\n";
    json << "  \"clockSourceKind\": \"" << jsonEscape(settings.clockSourceKind) << "\",\n";
    json << "  \"lockToDeviceUID\": \"" << jsonEscape(settings.lockToDeviceUID) << "\",\n";
    json << "  \"priority1\": " << settings.priority1 << ",\n";
    json << "  \"priority2\": " << settings.priority2 << ",\n";
    json << "  \"clockClass\": " << settings.clockClass << ",\n";
    json << "  \"clockAccuracy\": " << settings.clockAccuracy << ",\n";
    // Both: the exponent is what this driver reads back, and the rounded
    // milliseconds are what ManagerApp's PTP screen shows and writes. An app
    // that only knows the old keys keeps working, and loses only what
    // milliseconds could never express anyway.
    json << "  \"logSyncInterval\": " << static_cast<int>(settings.logSyncInterval) << ",\n";
    json << "  \"logAnnounceInterval\": " << static_cast<int>(settings.logAnnounceInterval) << ",\n";
    json << "  \"syncIntervalMs\": " << static_cast<long long>(std::llround(settings.syncIntervalMs()))
         << ",\n";
    json << "  \"announceIntervalMs\": "
         << static_cast<long long>(std::llround(settings.announceIntervalMs())) << ",\n";
    json << "  \"delayReqIntervalMs\": " << settings.delayReqIntervalMs << ",\n";
    json << "  \"delayMechanism\": \"" << jsonEscape(settings.delayMechanism) << "\",\n";
    json << "  \"dscp\": " << settings.dscp << "\n";
    json << "}\n";

    // An entry load() reads as off is replaced by the file only when it is a
    // dangling link or an empty directory. The file is written beside it first,
    // so a failed write leaves the entry where it was. Anything else is refused.
    if (isNonRegularEntry(configPath_)) {
        const std::string temp = configPath_ + ".tmp";
        {
            std::ofstream out(temp);
            if (!out.is_open()) {
                AES67_LOGF("PTPMasterSettingsManager: Failed to open %s for writing", temp.c_str());
                return false;
            }
            out << json.str();
        }
        std::error_code statusError;
        const auto status = std::filesystem::symlink_status(configPath_, statusError);
        const bool danglingLink = status.type() == std::filesystem::file_type::symlink &&
                                  !std::filesystem::exists(configPath_, statusError);
        std::error_code emptyError;
        const bool emptyDirectory = status.type() == std::filesystem::file_type::directory &&
                                    std::filesystem::is_empty(configPath_, emptyError) && !emptyError;
        std::error_code cleanupError;
        if (!danglingLink && !emptyDirectory) {
            std::filesystem::remove(temp, cleanupError);
            AES67_LOGF("PTPMasterSettingsManager: %s is not a file and is not empty; not saving over it",
                       configPath_.c_str());
            return false;
        }
        // remove() on a directory is rmdir: it fails if the directory has filled up since.
        std::error_code replaceError;
        if (emptyDirectory) std::filesystem::remove(configPath_, replaceError);
        if (!replaceError) std::filesystem::rename(temp, configPath_, replaceError);
        if (replaceError) {
            std::filesystem::remove(temp, cleanupError);
            AES67_LOGF("PTPMasterSettingsManager: Failed to replace %s", configPath_.c_str());
            return false;
        }
        AES67_LOGF("PTPMasterSettingsManager: Saved to %s", configPath_.c_str());
        return true;
    }

    std::ofstream file(configPath_);
    if (!file.is_open()) {
        AES67_LOGF("PTPMasterSettingsManager: Failed to open %s for writing", configPath_.c_str());
        return false;
    }
    file << json.str();
    AES67_LOGF("PTPMasterSettingsManager: Saved to %s", configPath_.c_str());
    return true;
}

} // namespace AES67
