//
// UnloadedStreams.h
// AES67 core
// The entries of the settings file that are not running, so that a save writes
// them back.
//
#pragma once

#include "NetworkEngine/JsonFields.h"
#include "Shared/Types.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace AES67 {

/// A saved stream that was not loaded.
struct UnloadedStream {
    StreamID id;          ///< As the file has it; null when it has none
    std::string name;
    std::string reason;   ///< Why it was not loaded
    std::string text;     ///< The entry itself, which is what is written back
};

/// The saved streams that were not loaded, in the order of the file. Each is
/// kept as text and not as what was understood of it, so an entry that cannot
/// be read, or has a field of a later version, comes back as it was.
class UnloadedStreams {
public:
    void keep(const std::string& text, std::string reason) {
        streams_.push_back({StreamID(extractStringField(text, "streamID").value_or("")),
                            extractStringField(text, "sessionName").value_or(""),
                            std::move(reason), text});
    }

    /// Lets go of the first with this id. Two entries can have one, and they
    /// need not be the same stream.
    bool forget(const StreamID& id) {
        if (id.isNull()) return false;
        const auto found = std::find_if(streams_.begin(), streams_.end(),
                                        [&id](const UnloadedStream& s) { return s.id == id; });
        if (found == streams_.end()) return false;
        streams_.erase(found);
        return true;
    }

    /// Lets go of every one that `isIt` says yes to.
    template <typename Predicate>
    void forgetIf(Predicate isIt) {
        streams_.erase(std::remove_if(streams_.begin(), streams_.end(), isIt), streams_.end());
    }

    void clear() { streams_.clear(); }

    const std::vector<UnloadedStream>& all() const { return streams_; }

private:
    std::vector<UnloadedStream> streams_;
};

} // namespace AES67
