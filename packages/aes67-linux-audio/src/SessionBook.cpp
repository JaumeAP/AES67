#include "SessionBook.h"

#include <utility>

namespace AES67::LinuxAudio {

bool SessionBook::open(const std::string& interfaceIP) {
    return listener_.initialize(interfaceIP) && listener_.start();
}

void SessionBook::tick() {
    std::map<std::string, std::optional<SDPSession>> now;
    sessions_.clear();
    for (const SAPAnnouncement& heard : listener_.getDiscoveredStreams()) {
        const std::string& text = heard.sessionDescription;
        if (now.count(text) != 0) continue;
        const auto known = read_.find(text);
        auto session = known != read_.end() ? known->second : SDPParser::parseString(text);
        if (session) sessions_.push_back(*session);
        now.emplace(text, std::move(session));
    }
    read_ = std::move(now);
}

}  // namespace AES67::LinuxAudio
