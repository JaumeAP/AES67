//
// StreamConfig.cpp
// AES67 macOS Driver - Build #10
// Stream configuration persistence implementation
//

#include "StreamConfig.h"
#include "Profiles/ConfigPaths.h"
#include "NetworkUtils.h"
#include "NetworkEngine/JsonEscape.h"
#include "../Driver/DebugLog.h"
#include <sstream>
#include <algorithm>
#include <filesystem>
#include <sys/stat.h>
#include <ctime>
#include <regex>
#include <cstdlib>

namespace AES67 {

// ============================================================================
// PersistedStreamConfig Implementation
// ============================================================================

bool PersistedStreamConfig::isValid() const {
    bool sdpValid = sdp.isValid();
    bool mappingValid = mapping.isValid();

    if (!sdpValid) {
        AES67_LOG("PersistedStreamConfig: SDP is invalid");
    }
    if (!mappingValid) {
        AES67_LOG("PersistedStreamConfig: Mapping is invalid");
    }

    return sdpValid && mappingValid;
}

// ============================================================================
// StreamConfigManager Implementation
// ============================================================================

StreamConfigManager::StreamConfigManager() {
    // An override is an instruction, not a hint about where to look: it settles
    // the matter, whether its file exists yet or another one does elsewhere.
    // Without it, search for an existing config, or use the default.
    const char* override_ = std::getenv("AES67_CONFIG_PATH");
    if (override_ != nullptr && override_[0] != '\0') {
        configPath_ = override_;
        AES67_LOGF("StreamConfigManager: AES67_CONFIG_PATH says: %s", configPath_.c_str());
    } else if (const std::string existingConfig = findExistingConfig(); !existingConfig.empty()) {
        configPath_ = existingConfig;
        AES67_LOGF("StreamConfigManager: Found config at: %s", configPath_.c_str());
    } else {
        // Nothing saved yet and nobody said where. The system-wide directory
        // is where an installed driver keeps its streams, and the Manager app
        // is what creates it, through an administrator prompt -- coreaudiod
        // runs as _coreaudiod and cannot make it itself, and neither can a
        // tool or a test. Picking it unconditionally meant the first save
        // failed for every one of those, and said so only in this log.
        //
        // So: the first of the same search paths this process could actually
        // write. The system one when it is already there, which keeps an
        // installed driver exactly where it was, and the per-user one
        // otherwise. The uninstaller already removes both
        // (Uninstaller/UninstallPlan.swift:19 and :21).
        configPath_ = firstWritableConfigPath(nullptr, defaultConfigFile_,
                                              /*systemBeforeHome=*/true);
        AES67_LOGF("StreamConfigManager: No existing config found, will use: %s", configPath_.c_str());
    }
    setConfigPath(configPath_);

    // Log available interfaces for debugging
    auto interfaces = NetworkUtils::getActiveInterfacesWithIPs();
    AES67_LOGF("StreamConfigManager: Available network interfaces (%zu):", interfaces.size());
    for (const auto& iface : interfaces) {
        AES67_LOGF("  - %s: %s", iface.first.c_str(), iface.second.c_str());
    }
}

std::vector<std::string> StreamConfigManager::getConfigSearchPaths() {
    // The log line is this manager's own: AES67_CONFIG_PATH is the override a
    // person reaches for while chasing which file is being read, and saying so
    // is half the answer.
    const char* envPath = std::getenv("AES67_CONFIG_PATH");
    if (envPath && envPath[0] != '\0') {
        AES67_LOGF("StreamConfigManager: AES67_CONFIG_PATH set to: %s", envPath);
    }
    return configSearchPaths("AES67_CONFIG_PATH", "streams.json");
}

std::string StreamConfigManager::findExistingConfig() {
    auto searchPaths = getConfigSearchPaths();

    for (const auto& path : searchPaths) {
        struct stat st;
        if (stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            AES67_LOGF("StreamConfigManager: Found config file at: %s", path.c_str());
            return path;
        }
    }

    return "";
}

StreamConfigManager::~StreamConfigManager() = default;

const std::string& StreamConfigManager::getConfigPath() const {
    return configPath_;
}

namespace {

/// A path in the home directory's settings folder that belongs to `path` alone,
/// and that `path` alone decides. '%' as well, or two could have the same.
std::string pathInHome(const std::string& path) {
    std::string name;
    for (const char c : std::filesystem::absolute(path).lexically_normal().string()) {
        if (c == '/') name += "%2F";
        else if (c == '%') name += "%25";
        else name += c;
    }
    return configSearchPaths(nullptr, name).front();
}

} // namespace

void StreamConfigManager::setConfigPath(const std::string& path) {
    configPath_ = path;
    const std::string inHome = pathInHome(path);
    store_ = std::make_unique<TextFile>(path, inHome + ".whole");
    copies_.clear();
    for (const std::string& place : {path, inHome}) {
        copies_.push_back({std::make_unique<TextFile>(place + ".bak"),
                           std::make_unique<TextFile>(place + ".damaged")});
    }
    loaded_ = false;
    backupOwed_ = false;
}

StreamConfigManager::StreamConfigManager(std::unique_ptr<TextStore> store,
                                         std::unique_ptr<TextStore> backup,
                                         std::unique_ptr<TextStore> damaged)
    : store_(std::move(store)) {
    copies_.push_back({std::move(backup), std::move(damaged)});
}

namespace {

/// Whether every stream of this text could be given back.
bool isGoodList(const std::string& text) {
    const auto list = StreamConfigManager::entriesFromJSON(text);
    return list && list->whole && !list->streams.empty();
}

} // namespace

bool StreamConfigManager::backUpIfOwed() {
    if (!backupOwed_) return true;

    // As it is now: what could not be read then may be readable, or gone.
    const StoredText saved = store_->read();
    if (saved.status == StoredText::Status::Unreadable) return false;
    // An empty text has nothing to lose, and its copy would replace one that has.
    backupOwed_ = !saved.text.empty() &&
                  std::none_of(copies_.begin(), copies_.end(), [&](const Copies& to) {
                      const StoredText there = to.backup->read();
                      const bool mayBeBetter = there.status == StoredText::Status::Unreadable ||
                                               isGoodList(there.text);
                      const bool toDamaged = mayBeBetter && !isGoodList(saved.text);
                      return (toDamaged ? to.damaged : to.backup)->write(saved.text);
                  });
    return !backupOwed_;
}

bool StreamConfigManager::saveConfig(const std::vector<PersistedStreamConfig>& configs,
                                     const std::vector<std::string>& kept) {
    if (!loaded_) {
        AES67_LOGF("StreamConfigManager: Not saving over '%s', which has not been read yet",
                   configPath_.c_str());
        return false;
    }
    if (!backUpIfOwed()) {
        AES67_LOGF("StreamConfigManager: Not saving over '%s', which was not understood and "
                   "could not be backed up", configPath_.c_str());
        return false;
    }
    if (!store_->write(toJSON(configs, kept))) {
        AES67_LOGF("StreamConfigManager: Not saved to '%s'", configPath_.c_str());
        return false;
    }
    AES67_LOGF("StreamConfigManager: Saved %zu stream configurations to '%s', and %zu that are not loaded",
               configs.size(), configPath_.c_str(), kept.size());
    return true;
}

SavedStreams StreamConfigManager::load() {
    backupOwed_ = false;
    loaded_ = true;
    const StoredText saved = store_->read();
    if (saved.status == StoredText::Status::Nothing) {
        AES67_LOGF("StreamConfigManager: Nothing saved in '%s'", configPath_.c_str());
        return {};
    }

    std::optional<SavedStreamList> list;
    if (saved.status == StoredText::Status::Read) list = entriesFromJSON(saved.text);
    if (!list || !list->whole) {
        // It stays where it is: without it the next start would take this for
        // a machine that has never saved a stream.
        AES67_LOGF("WARNING: StreamConfigManager: '%s' is not understood whole, backing it up",
                   configPath_.c_str());
        backupOwed_ = true;
        backUpIfOwed();
    }
    if (!list) return {SavedStatus::Unreadable, {}};

    AES67_LOGF("StreamConfigManager: Read %zu saved streams from '%s'", list->streams.size(),
               configPath_.c_str());
    return {SavedStatus::Read, std::move(list->streams)};
}

namespace {

/// What could be read of each, in order.
std::vector<PersistedStreamConfig> readable(std::vector<SavedStream> streams) {
    std::vector<PersistedStreamConfig> configs;
    for (SavedStream& stream : streams) {
        if (stream.config) configs.push_back(std::move(*stream.config));
    }
    return configs;
}

} // namespace

std::optional<std::vector<PersistedStreamConfig>> StreamConfigManager::loadConfig() {
    SavedStreams saved = load();
    if (saved.status != SavedStatus::Read) return std::nullopt;
    return readable(std::move(saved.entries));
}

// ============================================================================
// JSON Serialization
// ============================================================================

std::string StreamConfigManager::toJSON(const std::vector<PersistedStreamConfig>& configs,
                                        const std::vector<std::string>& kept) {
    std::ostringstream json;
    json << "{\n";
    json << "  \"version\": \"1.0\",\n";
    json << "  \"streams\": [\n";

    bool first = true;
    for (const auto& config : configs) {
        if (!first) json << ",\n";
        first = false;

        json << "    " << configToJSON(config);
    }
    for (const std::string& entry : kept) {
        if (!first) json << ",\n";
        first = false;

        json << "    " << entry;
    }

    json << "\n  ]\n";
    json << "}";

    return json.str();
}

std::string StreamConfigManager::configToJSON(const PersistedStreamConfig& config) {
    std::ostringstream json;
    json << "{\n";
    json << "      \"enabled\": " << (config.enabled ? "true" : "false") << ",\n";
    json << "      \"isTransmit\": " << (config.isTransmit ? "true" : "false") << ",\n";
    json << "      \"description\": \"" << jsonEscape(config.description) << "\",\n";
    json << "      \"createdTimestamp\": " << config.createdTimestamp << ",\n";
    json << "      \"modifiedTimestamp\": " << config.modifiedTimestamp << ",\n";
    json << "      \"jitterBufferDepth\": " << config.jitterBufferDepth << ",\n";
    json << "      \"networkInterface\": \"" << jsonEscape(config.networkInterfaceSetting.value_or(config.networkInterface))
         << "\",\n";
    json << "      \"sdp\": " << sdpToJSON(config.sdp) << ",\n";
    json << "      \"mapping\": " << mappingToJSON(config.mapping) << "\n";
    json << "    }";

    return json.str();
}

std::string StreamConfigManager::sdpToJSON(const SDPSession& sdp) {
    std::ostringstream json;
    json << "{\n";
    json << "        \"sessionName\": \"" << jsonEscape(sdp.sessionName) << "\",\n";
    json << "        \"sessionInfo\": \"" << jsonEscape(sdp.sessionInfo) << "\",\n";
    json << "        \"sessionID\": " << sdp.sessionID << ",\n";
    json << "        \"sessionVersion\": " << sdp.sessionVersion << ",\n";
    json << "        \"originUsername\": \"" << jsonEscape(sdp.originUsername) << "\",\n";
    json << "        \"originAddress\": \"" << jsonEscape(sdp.originAddress) << "\",\n";
    json << "        \"connectionAddress\": \"" << jsonEscape(sdp.connectionAddress) << "\",\n";
    json << "        \"ttl\": " << static_cast<int>(sdp.ttl) << ",\n";
    json << "        \"port\": " << sdp.port << ",\n";
    json << "        \"payloadType\": " << static_cast<int>(sdp.payloadType) << ",\n";
    json << "        \"encoding\": \"" << jsonEscape(sdp.encoding) << "\",\n";
    json << "        \"sampleRate\": " << sdp.sampleRate << ",\n";
    json << "        \"numChannels\": " << sdp.numChannels << ",\n";
    json << "        \"ptimeUs\": " << sdp.ptimeUs << ",\n";
    json << "        \"framecount\": " << sdp.framecount << ",\n";
    json << "        \"sourceAddress\": \"" << jsonEscape(sdp.sourceAddress) << "\",\n";
    // Kept apart from sourceAddress, so that a stream saved before this field
    // existed comes back without a filter rather than with one its
    // description may never have asked for. Each entry is an attribute value.
    json << "        \"sourceFilters\": [";
    for (size_t i = 0; i < sdp.sourceFilters.size(); i++) {
        if (i > 0) json << ", ";
        json << '"' << jsonEscape(sdp.sourceFilters[i].toString()) << '"';
    }
    json << "],\n";
    if (sdp.senderName) {
        json << "        \"senderName\": \"" << jsonEscape(*sdp.senderName) << "\",\n";
    }
    if (sdp.sourceChosen) json << "        \"sourceChosen\": true,\n";
    json << "        \"ptpDomain\": " << sdp.ptpDomain << ",\n";
    json << "        \"ptpMasterMAC\": \"" << jsonEscape(sdp.ptpMasterMAC) << "\",\n";
    json << "        \"mediaClockType\": \"" << jsonEscape(sdp.mediaClockType) << "\",\n";
    json << "        \"direction\": \"" << jsonEscape(sdp.direction) << "\"\n";
    json << "      }";

    return json.str();
}

std::string StreamConfigManager::mappingToJSON(const ChannelMapping& mapping) {
    std::ostringstream json;
    json << "{\n";
    json << "        \"streamID\": \"" << mapping.streamID.toString() << "\",\n";
    json << "        \"streamName\": \"" << jsonEscape(mapping.streamName) << "\",\n";
    json << "        \"streamChannelCount\": " << mapping.streamChannelCount << ",\n";
    json << "        \"streamChannelOffset\": " << mapping.streamChannelOffset << ",\n";
    json << "        \"deviceChannelStart\": " << mapping.deviceChannelStart << ",\n";
    json << "        \"deviceChannelCount\": " << mapping.deviceChannelCount << ",\n";
    // Pairs laid out flat -- stream channel, device channel, stream channel,
    // device channel -- because a stream channel may land on more than one of
    // the device's and an array indexed by stream channel cannot say so. Flat
    // rather than a list of objects because the reader pulls this block out
    // with a regex that allows one level of braces and no more.
    //
    // The older shape, one device channel per stream channel in order, is
    // still read, so a file written before this keeps working.
    json << "        \"routes\": [";

    for (size_t i = 0; i < mapping.routes.size(); i++) {
        if (i > 0) json << ", ";
        json << mapping.routes[i].streamChannel << ", " << mapping.routes[i].deviceChannel;
    }

    json << "]\n";
    json << "      }";

    return json.str();
}

// ============================================================================
// JSON Deserialization
// ============================================================================

namespace {

bool isBracket(char c) { return c == '[' || c == ']' || c == '{' || c == '}'; }

/// A line as the writer makes them, one field with a string or a list of
/// strings, with every bracket between the first and the last quote of the value
/// escaped: a quote too many or too few in a file somebody edited does not let
/// one end the list. Nothing for any other line, and for one with a further
/// field after the value.
std::optional<std::string> fieldLineEscaped(const std::string& line) {
    static const std::regex field(R"(^\s*"[A-Za-z]+"\s*:\s*[\["])");
    std::smatch match;
    if (!std::regex_search(line, match, field)) return std::nullopt;
    const size_t first = line.find('"', static_cast<size_t>(match.length()) - 1);
    const size_t last = line.rfind('"');
    if (first == std::string::npos || first >= last) return std::nullopt;
    static const std::regex anotherField(R"(,\s*"[A-Za-z]+"\s*:)");
    if (std::regex_search(line.cbegin() + static_cast<std::ptrdiff_t>(first), line.cend(),
                          anotherField)) {
        return std::nullopt;
    }

    std::string escaped = line.substr(0, first);
    for (size_t i = first; i <= last; ++i) {
        if (isBracket(line[i])) escaped += jsonEscape(std::string(1, line[i]));
        else escaped += line[i];
    }
    return escaped + line.substr(last + 1);
}

/// `json` with the brackets inside its strings escaped, as jsonEscape() writes
/// them. Files from before it did have them as they are, and everything below
/// counts brackets.
///
/// Line by line, since no string of JSON goes over a line's end. One that is
/// still open there has a quote too many, in a file somebody edited; what in it
/// is a string is not known, and it is left as it was.
std::string bracketsInStringsEscaped(const std::string& json) {
    std::string out;
    out.reserve(json.size());
    std::istringstream lines(json);
    for (std::string line; std::getline(lines, line);) {
        if (const auto field = fieldLineEscaped(line)) {
            out += *field;
            out += '\n';
            continue;
        }
        std::string escaped;
        bool inString = false;
        for (size_t i = 0; i < line.size(); ++i) {
            const char c = line[i];
            if (inString && c == '\\' && i + 1 < line.size()) {
                escaped += c;
                escaped += line[++i];
            } else if (inString && isBracket(c)) {
                escaped += jsonEscape(std::string(1, c));
            } else {
                if (c == '"') inString = !inString;
                escaped += c;
            }
        }
        out += inString ? line : escaped;
        out += '\n';
    }
    return out;
}

} // namespace

std::optional<std::vector<PersistedStreamConfig>> StreamConfigManager::fromJSON(const std::string& text) {
    auto list = entriesFromJSON(text);
    if (!list) return std::nullopt;
    return readable(std::move(list->streams));
}

std::optional<SavedStreamList> StreamConfigManager::entriesFromJSON(const std::string& text) {
    const std::string json = bracketsInStringsEscaped(text);
    SavedStreamList list;

    // Find streams array manually (regex with . doesn't match newlines by default)
    size_t arrayStart = json.find("\"streams\"");
    if (arrayStart == std::string::npos) {
        AES67_LOG("StreamConfigManager: Failed to find streams field in JSON");
        return std::nullopt;
    }

    size_t bracketStart = json.find('[', arrayStart);
    if (bracketStart == std::string::npos) {
        AES67_LOG("StreamConfigManager: Failed to find streams array opening bracket");
        return std::nullopt;
    }

    // Find matching closing bracket
    int bracketDepth = 0;
    size_t bracketEnd = std::string::npos;
    for (size_t i = bracketStart; i < json.length(); i++) {
        if (json[i] == '[') bracketDepth++;
        else if (json[i] == ']') {
            bracketDepth--;
            if (bracketDepth == 0) {
                bracketEnd = i;
                break;
            }
        }
    }

    if (bracketEnd == std::string::npos) {
        AES67_LOG("StreamConfigManager: Failed to find streams array closing bracket");
        return std::nullopt;
    }

    std::string streamsContent = json.substr(bracketStart + 1, bracketEnd - bracketStart - 1);

    // Split stream objects (basic split on }{ pattern)
    std::vector<std::string> streamObjects;
    int braceDepth = 0;
    std::string currentObject;

    for (size_t i = 0; i < streamsContent.length(); i++) {
        char c = streamsContent[i];
        currentObject += c;

        if (c == '{') {
            braceDepth++;
        } else if (c == '}') {
            braceDepth--;
            // No emptiness test: the '}' was appended above, so the object
            // holds at least that character.
            if (braceDepth == 0) {
                streamObjects.push_back(currentObject);
                currentObject.clear();
            }
        }
    }

    // Half an entry, after a bracket in it was taken for the end of the list.
    list.whole = currentObject.find_first_not_of(", \t\r\n") == std::string::npos;

    // Parse each stream object
    for (const auto& obj : streamObjects) {
        // From its own brace: what comes before it separates it from the last.
        list.streams.push_back(entryFromJSON(obj.substr(obj.find('{'))));
    }

    return list;
}

SavedStream StreamConfigManager::entryFromJSON(std::string text) {
    SavedStream stream{std::move(text), std::nullopt};
    try {
        stream.config = configFromJSON(stream.text);
    } catch (const std::exception& e) {
        // A number out of range, in a file somebody edited.
        AES67_LOGF("StreamConfigManager: Stream entry not read: %s", e.what());
    }
    return stream;
}

std::optional<PersistedStreamConfig> StreamConfigManager::configFromJSON(const std::string& json) {
    PersistedStreamConfig config;

    // Parse top-level fields
    if (auto enabled = extractBoolField(json, "enabled")) {
        config.enabled = *enabled;
    }

    if (auto desc = extractStringField(json, "description")) {
        config.description = *desc;
    }

    if (auto created = extractUInt64Field(json, "createdTimestamp")) {
        config.createdTimestamp = *created;
    }

    if (auto modified = extractUInt64Field(json, "modifiedTimestamp")) {
        config.modifiedTimestamp = *modified;
    }

    if (auto jbDepth = extractUInt64Field(json, "jitterBufferDepth")) {
        config.jitterBufferDepth = static_cast<size_t>(*jbDepth);
    }

    if (auto iface = extractStringField(json, "networkInterface")) {
        // Resolve interface name or "auto" to IP address
        const std::string& ifaceSpec = *iface;
        config.networkInterfaceSetting = ifaceSpec;

        if (ifaceSpec == "auto" || ifaceSpec.empty()) {
            // Auto-detect best interface
            std::string resolved = NetworkUtils::resolveInterfaceToIP("");
            if (!resolved.empty()) {
                config.networkInterface = resolved;
                AES67_LOGF("StreamConfigManager: Auto-detected interface IP: %s", resolved.c_str());
            } else {
                AES67_LOG("StreamConfigManager: Warning - could not auto-detect interface");
                config.networkInterface = "";
            }
        } else if (!NetworkUtils::isIPv4Address(ifaceSpec)) {
            // It's an interface name like "en0" - resolve to IP
            std::string resolved = NetworkUtils::getInterfaceIP(ifaceSpec);
            if (!resolved.empty()) {
                config.networkInterface = resolved;
                AES67_LOGF("StreamConfigManager: Resolved interface '%s' to IP: %s",
                           ifaceSpec.c_str(), resolved.c_str());
            } else {
                AES67_LOGF("StreamConfigManager: Warning - interface '%s' not found, using as-is",
                           ifaceSpec.c_str());
                config.networkInterface = ifaceSpec;
            }
        } else {
            // Already an IP address
            config.networkInterface = ifaceSpec;
        }
    } else {
        // No interface specified - auto-detect
        config.networkInterfaceSetting = "";
        std::string resolved = NetworkUtils::resolveInterfaceToIP("");
        if (!resolved.empty()) {
            config.networkInterface = resolved;
            AES67_LOGF("StreamConfigManager: No interface specified, auto-detected: %s", resolved.c_str());
        }
    }

    // Extract SDP object
    std::regex sdpRegex(R"("sdp"\s*:\s*\{([^}]+(?:\{[^}]+\})?[^}]*)\})");
    std::smatch sdpMatch;
    if (std::regex_search(json, sdpMatch, sdpRegex)) {
        std::string sdpJson = "{" + sdpMatch[1].str() + "}";
        auto sdp = sdpFromJSON(sdpJson);
        if (sdp) {
            config.sdp = *sdp;
        } else {
            AES67_LOG("StreamConfigManager: Failed to parse SDP from JSON");
            return std::nullopt;
        }
    }

    // After the SDP, because of what it falls back on. A file written before
    // this field existed has to keep working, and the only thing such a file
    // carries about the role is the direction the stream was announced with --
    // which is exactly what used to be read, and is why this field exists.
    if (auto isTransmit = extractBoolField(json, "isTransmit")) {
        config.isTransmit = *isTransmit;
    } else {
        config.isTransmit = config.sdp.direction == "sendonly" ||
                            config.sdp.direction == "sendrecv";
    }

    // Extract mapping object
    std::regex mappingRegex(R"("mapping"\s*:\s*\{([^}]+(?:\{[^}]+\})?[^}]*)\})");
    std::smatch mappingMatch;
    if (std::regex_search(json, mappingMatch, mappingRegex)) {
        std::string mappingJson = "{" + mappingMatch[1].str() + "}";
        auto mapping = mappingFromJSON(mappingJson);
        if (mapping) {
            config.mapping = *mapping;
        } else {
            AES67_LOG("StreamConfigManager: Failed to parse mapping from JSON");
            return std::nullopt;
        }
    }

    // Validate
    if (!config.isValid()) {
        AES67_LOG("StreamConfigManager: Parsed config is invalid");
        return std::nullopt;
    }

    return config;
}

std::optional<SDPSession> StreamConfigManager::sdpFromJSON(const std::string& json) {
    SDPSession sdp;

    if (auto val = extractStringField(json, "sessionName")) sdp.sessionName = *val;
    if (auto val = extractStringField(json, "sessionInfo")) sdp.sessionInfo = *val;
    if (auto val = extractUInt64Field(json, "sessionID")) sdp.sessionID = *val;
    if (auto val = extractUInt64Field(json, "sessionVersion")) sdp.sessionVersion = *val;
    if (auto val = extractStringField(json, "originUsername")) sdp.originUsername = *val;
    if (auto val = extractStringField(json, "originAddress")) sdp.originAddress = *val;
    if (auto val = extractStringField(json, "connectionAddress")) sdp.connectionAddress = *val;
    if (auto val = extractUInt8Field(json, "ttl")) sdp.ttl = *val;
    if (auto val = extractUInt16Field(json, "port")) sdp.port = *val;
    if (auto val = extractUInt8Field(json, "payloadType")) sdp.payloadType = *val;
    if (auto val = extractStringField(json, "encoding")) sdp.encoding = *val;
    if (auto val = extractUInt32Field(json, "sampleRate")) sdp.sampleRate = static_cast<double>(*val);
    if (auto val = extractUInt16Field(json, "numChannels")) sdp.numChannels = *val;
    // "ptimeUs" is the current field. "ptime" is what files written
    // before packet time moved to microseconds hold, in milliseconds —
    // read it so an existing streams.json keeps working rather than
    // silently loading a zero packet time.
    if (auto val = extractUInt32Field(json, "ptimeUs")) {
        sdp.ptimeUs = *val;
    } else if (auto legacyMs = extractUInt32Field(json, "ptime")) {
        sdp.ptimeUs = *legacyMs * 1000;
    }
    if (auto val = extractUInt32Field(json, "framecount")) sdp.framecount = *val;
    if (auto val = extractStringField(json, "sourceAddress")) sdp.sourceAddress = *val;
    bool filtersRead = true;
    for (const std::string& text : extractStringArray(json, "sourceFilters", &filtersRead)) {
        if (const auto filter = SDPSourceFilter::parse(text)) sdp.sourceFilters.push_back(*filter);
        else filtersRead = false;
    }
    sdp.senderName = extractStringField(json, "senderName");
    sdp.sourceChosen = extractBoolField(json, "sourceChosen").value_or(false);
    if (!filtersRead) {
        // A choice with its filter lost would stand over the sender's own
        // filters and open the stream to any source.
        AES67_LOGF("WARNING: StreamConfigManager: a source filter of '%s' cannot be read",
                   sdp.sessionName.c_str());
        sdp.sourceChosen = false;
    }
    if (auto val = extractIntField(json, "ptpDomain")) sdp.ptpDomain = *val;
    if (auto val = extractStringField(json, "ptpMasterMAC")) sdp.ptpMasterMAC = *val;
    if (auto val = extractStringField(json, "mediaClockType")) sdp.mediaClockType = *val;
    if (auto val = extractStringField(json, "direction")) sdp.direction = *val;

    return sdp;
}

std::optional<ChannelMapping> StreamConfigManager::mappingFromJSON(const std::string& json) {
    ChannelMapping mapping;

    if (auto val = extractStringField(json, "streamID")) {
        mapping.streamID = StreamID(*val);
    }
    if (auto val = extractStringField(json, "streamName")) mapping.streamName = *val;
    if (auto val = extractUInt16Field(json, "streamChannelCount")) mapping.streamChannelCount = *val;
    if (auto val = extractUInt16Field(json, "streamChannelOffset")) mapping.streamChannelOffset = *val;
    if (auto val = extractUInt16Field(json, "deviceChannelStart")) mapping.deviceChannelStart = *val;
    if (auto val = extractUInt16Field(json, "deviceChannelCount")) mapping.deviceChannelCount = *val;

    // Routes: flat pairs of stream channel and device channel.
    std::regex routesRegex(R"("routes"\s*:\s*\[([^\]]*)\])");
    std::smatch routesMatch;
    if (std::regex_search(json, routesMatch, routesRegex)) {
        const std::string content = routesMatch[1].str();
        std::vector<int> numbers;
        std::regex numberRegex(R"((\d+))");
        for (std::sregex_iterator it(content.begin(), content.end(), numberRegex), end; it != end;
             ++it) {
            numbers.push_back(std::stoi((*it)[1].str()));
        }
        // An odd count is a half-written pair, and a route with no
        // destination is not one: the last number is dropped rather than
        // guessed at.
        for (size_t i = 0; i + 1 < numbers.size(); i += 2) {
            ChannelRoute route;
            route.streamChannel = static_cast<uint16_t>(numbers[i]);
            route.deviceChannel = static_cast<uint16_t>(numbers[i + 1]);
            mapping.routes.push_back(route);
        }
        return mapping;
    }

    // The shape written before routes existed: one device channel per stream
    // channel, in order, with -1 for a channel that was not carried. Read so
    // that a device does not lose its patch the first time it is upgraded.
    std::regex arrayRegex(R"("channelMap"\s*:\s*\[([^\]]*)\])");
    std::smatch arrayMatch;
    if (std::regex_search(json, arrayMatch, arrayRegex)) {
        std::string arrayContent = arrayMatch[1].str();
        std::regex numberRegex(R"((-?\d+))");
        std::sregex_iterator it(arrayContent.begin(), arrayContent.end(), numberRegex);
        std::sregex_iterator end;

        uint16_t streamChannel = 0;
        while (it != end) {
            const int value = std::stoi((*it)[1].str());
            if (value >= 0) {
                ChannelRoute route;
                route.streamChannel = streamChannel;
                route.deviceChannel = static_cast<uint16_t>(value);
                mapping.routes.push_back(route);
            }
            ++streamChannel;
            ++it;
        }
    }

    return mapping;
}

// ============================================================================
// Helper Functions
// ============================================================================

PersistedStreamConfig StreamConfigManager::createConfig(
    const SDPSession& sdp,
    const ChannelMapping& mapping,
    const std::string& description
) {
    PersistedStreamConfig config;
    config.sdp = sdp;
    config.mapping = mapping;
    config.description = description;
    config.enabled = true;
    config.createdTimestamp = getCurrentTimestamp();
    config.modifiedTimestamp = config.createdTimestamp;

    return config;
}

uint64_t StreamConfigManager::getCurrentTimestamp() {
    return static_cast<uint64_t>(std::time(nullptr));
}

// ============================================================================
// JSON Field Extraction Helpers
// ============================================================================

} // namespace AES67
