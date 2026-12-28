#include "JsonKeys.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AES67::LinuxAudio {

using Ravenna::JsonValue;

JsonKeys::JsonKeys(const JsonValue& object, std::string path)
    : object_(object), path_(std::move(path)) {
    if (!object.isObject()) {
        throw SettingsFault(path_.empty() ? "the file" : path_, "has to be an object, { ... }");
    }
}

std::string JsonKeys::pathOf(const std::string& key) const {
    return path_.empty() ? key : path_ + "." + key;
}

bool JsonKeys::has(const std::string& key) {
    asked_.insert(key);
    return object_.has(key);
}

const JsonValue& JsonKeys::value(const std::string& key) {
    if (!has(key)) throw SettingsFault(pathOf(key), "is missing");
    return object_[key];
}

std::string JsonKeys::text(const std::string& key) {
    const JsonValue& found = value(key);
    if (!found.isString() || found.asString().empty()) {
        throw SettingsFault(pathOf(key), "has to be text in quotes");
    }
    const std::string& text = found.asString();
    if (std::any_of(text.begin(), text.end(),
                    [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7F; })) {
        throw SettingsFault(pathOf(key), "has a line break or another control character in it");
    }
    return text;
}

std::string JsonKeys::text(const std::string& key, const std::string& fallback) {
    return has(key) ? text(key) : fallback;
}

long wholeNumber(const JsonValue& value, const std::string& path, long least, long most) {
    const double number = value.asNumber();
    if (!value.isNumber() || number != std::floor(number) ||
        number < static_cast<double>(least) || number > static_cast<double>(most)) {
        throw SettingsFault(path, "has to be a whole number from " + std::to_string(least) +
                                      " to " + std::to_string(most));
    }
    return static_cast<long>(number);
}

long JsonKeys::number(const std::string& key, long least, long most) {
    return wholeNumber(value(key), pathOf(key), least, most);
}

long JsonKeys::number(const std::string& key, long least, long most, long fallback) {
    return has(key) ? number(key, least, most) : fallback;
}

void JsonKeys::refuseOthers() const {
    for (const auto& [key, unused] : object_.asObject()) {
        if (asked_.count(key) == 0) throw SettingsFault(pathOf(key), "is not a setting here");
    }
}

}  // namespace AES67::LinuxAudio
