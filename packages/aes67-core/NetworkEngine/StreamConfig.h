//
// StreamConfig.h
// AES67 macOS Driver - Build #10
// Stream configuration persistence with JSON serialization
//

#pragma once

#include "../Shared/Types.h"
#include "../Driver/SDPParser.h"
#include "StreamChannelMapper.h"
#include <string>
#include <vector>
#include "NetworkEngine/JsonFields.h"

#include <optional>
#include <filesystem>

namespace AES67 {

//
// Persisted Stream Configuration
//
// Complete stream configuration including SDP session and channel mapping
// Used for saving/loading stream configurations across driver restarts
//
struct PersistedStreamConfig {
    SDPSession sdp;
    ChannelMapping mapping;

    // Metadata
    bool enabled{true};              // Whether stream is active

    // Which direction this stream runs in, recorded rather than inferred.
    //
    // It used to be read back out of `sdp.direction`, which describes the
    // stream to whoever receives the DESCRIPTION -- a sender announces
    // `a=recvonly`, because a reader of that announcement can only receive,
    // and every device on the network writes it that way. Deriving the role
    // from it restored every transmit stream as a receiver: silent, total TX
    // loss with the channels counted as RX. Writing "sendonly" into the
    // announcement to fix that put a line on the wire that no Dante device,
    // no RAVENNA daemon and no other AES67 sender writes. The role belongs
    // here, in this file, which nobody else reads.
    bool isTransmit{false};
    std::string description;         // User-provided description
    uint64_t createdTimestamp{0};    // When stream was added
    uint64_t modifiedTimestamp{0};   // Last modification

    // Jitter buffer configuration: 0 = default (256 slots).
    // Values are clamped to [32, 4096] and rounded up to next power of 2.
    size_t jitterBufferDepth{0};

    // Network interface for multicast binding (e.g., "en0" or "192.168.1.10").
    // Empty string = bind to INADDR_ANY (all interfaces).
    std::string networkInterface;

    // The same as the file has it. Loading turns a name, "auto" or nothing into
    // the address it means that day; what is saved again is what was asked for.
    // Unset for a configuration that did not come from a file.
    std::optional<std::string> networkInterfaceSetting;

    // Validation
    bool isValid() const;
};

/// One entry of the settings file: what it says, and what was understood of it,
/// if anything was.
struct SavedStream {
    std::string text;
    std::optional<PersistedStreamConfig> config;
};

struct SavedStreamList {
    std::vector<SavedStream> streams;
    /// Whether all of the list was read. When not, there is more in the file
    /// than in `streams`.
    bool whole{true};
};

//
// Stream Configuration Manager
//
// Handles saving and loading stream configurations to/from disk
// Configurations are stored in JSON format at:
// /Library/Application Support/AES67Driver/streams.json
//
class StreamConfigManager {
public:
    StreamConfigManager();
    ~StreamConfigManager();

    //
    // Configuration File Management
    //

    /// Get the active configuration file path (first found in search order).
    const std::string& getConfigPath() const;

    /// Set a custom configuration file path (overrides search).
    void setConfigPath(const std::string& path);

    /// Ensure the configuration directory exists.
    bool ensureConfigDirectoryExists();

    /// Get all config search paths in order of priority.
    /// Search order:
    ///   1. AES67_CONFIG_PATH environment variable (if set)
    ///   2. ~/Library/Application Support/AES67Driver/streams.json (user)
    ///   3. /Library/Application Support/AES67Driver/streams.json (system)
    static std::vector<std::string> getConfigSearchPaths();

    /// Find first existing config file from search paths.
    /// @return Path to existing config, or empty string if none found.
    static std::string findExistingConfig();

    //
    // Save/Load Operations
    //

    /// Whether there is something where the file goes, readable or not.
    bool fileExists() const;

    /// Writes these streams to the file, and after them the entries of `kept`
    /// as they are (SavedStream::text). False, with the file as it was, when
    /// what is in it could not be read and could not be copied to a .bak either.
    bool saveConfig(const std::vector<PersistedStreamConfig>& configs,
                    const std::vector<std::string>& kept = {});

    /// Every entry of the file. Nothing when there is no file or no list in it.
    /// One that is not read whole is copied to a .bak, and stays where it is
    /// until the next save.
    std::optional<std::vector<SavedStream>> loadEntries();

    /// The streams of the file that could be read.
    std::optional<std::vector<PersistedStreamConfig>> loadConfig();

    // Save a single stream configuration (append or update)
    bool saveStream(const PersistedStreamConfig& config);

    // Remove a stream from saved configuration
    bool removeStream(const StreamID& id);

    //
    // JSON Serialization
    //

    // Convert stream configs to JSON string, with the entries of `kept` after them
    static std::string toJSON(const std::vector<PersistedStreamConfig>& configs,
                              const std::vector<std::string>& kept = {});

    /// The entries of a settings file, or nothing when it has no list of them.
    static std::optional<SavedStreamList> entriesFromJSON(const std::string& text);

    // Parse stream configs from JSON string
    static std::optional<std::vector<PersistedStreamConfig>> fromJSON(const std::string& text);

    // Convert single config to JSON object string
    static std::string configToJSON(const PersistedStreamConfig& config);

    // Parse single config from JSON object string
    static std::optional<PersistedStreamConfig> configFromJSON(const std::string& json);

    //
    // Helper Functions
    //

    // Create a persisted config from SDP and mapping
    static PersistedStreamConfig createConfig(
        const SDPSession& sdp,
        const ChannelMapping& mapping,
        const std::string& description = ""
    );

    // Get current Unix timestamp (seconds since epoch)
    static uint64_t getCurrentTimestamp();

private:
    std::string configPath_;
    std::string defaultConfigFile_{"streams.json"};

    /// The file has something that was not read and that no .bak has.
    bool backupOwed_{false};
    /// Copies the file to its .bak if that is owed. False when it cannot.
    bool backUpIfOwed();

    // Helper methods for JSON serialization. The escaper is AES67::jsonEscape
    // in JsonEscape.h: this class used to carry a second copy that omitted
    // \b, \f and the \u00XX form for control characters, which is the loss
    // that header says it was consolidated to end.
    static std::string sdpToJSON(const SDPSession& sdp);
    static std::string mappingToJSON(const ChannelMapping& mapping);

    // Helper methods for JSON deserialization
    static std::optional<SDPSession> sdpFromJSON(const std::string& json);
    static std::optional<ChannelMapping> mappingFromJSON(const std::string& json);

    // Simple JSON parsing helpers
};

} // namespace AES67
