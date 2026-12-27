//
// JsonKeys.h
// AES67 Linux audio
//
// Reads the members of a JSON object and says which one is wrong. A key it was
// never asked for is wrong too: a misspelt one would otherwise be a setting
// that silently does nothing.
//
#pragma once

#include "Ravenna/Json.h"

#include <set>
#include <stdexcept>
#include <string>

namespace AES67::LinuxAudio {

/// Carries "key: what is the matter" to parseSettings(), and no further.
class SettingsFault : public std::runtime_error {
public:
    SettingsFault(const std::string& key, const std::string& what)
        : std::runtime_error(key + ": " + what) {}
};

class JsonKeys {
public:
    /// `path` is what the object itself is called, empty for the whole file.
    JsonKeys(const Ravenna::JsonValue& object, std::string path);

    bool has(const std::string& key);

    /// "senders[0].port"
    std::string pathOf(const std::string& key) const;

    const Ravenna::JsonValue& value(const std::string& key);

    /// Text that is there, is not empty and is all on one line: names end up
    /// in session descriptions, where a line break starts another field.
    std::string text(const std::string& key);
    std::string text(const std::string& key, const std::string& fallback);

    long number(const std::string& key, long least, long most);
    long number(const std::string& key, long least, long most, long fallback);

    /// To be called last: throws on the first key nobody asked for.
    void refuseOthers() const;

private:
    const Ravenna::JsonValue& object_;
    std::string path_;
    std::set<std::string> asked_;
};

/// The same for a number that is not a member: `path` says what it is.
long wholeNumber(const Ravenna::JsonValue& value, const std::string& path, long least, long most);

}  // namespace AES67::LinuxAudio
