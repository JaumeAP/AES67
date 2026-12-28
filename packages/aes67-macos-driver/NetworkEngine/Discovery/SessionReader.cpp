//
// SessionReader.cpp
// AES67 macOS Driver
//

#include "SessionReader.h"

#include <utility>

namespace AES67 {

void SessionReader::read(const std::vector<SAPAnnouncement>& heard) {
    std::map<std::string, Reading> now;
    sessions_.clear();
    refused_.clear();
    for (const SAPAnnouncement& one : heard) {
        // The same text may come from two hosts, and only one is its origin.
        const std::string& text = one.sessionDescription;
        auto known = now.find(text);
        if (known == now.end()) {
            if (auto before = read_.extract(text)) {
                known = now.insert(std::move(before)).position;
            } else {
                known = now.emplace(text, Reading{}).first;
                known->second.session = SDPParser::parseString(text, &known->second.refusal);
            }
        }
        const auto& [session, refusal] = known->second;
        if (!session) {
            refused_.push_back({one.sessionName, "cannot be used: " + refusal});
        } else if (isFromItsOrigin(*session, one.sourceAddress)) {
            sessions_.emplace_back(*session, one.lastSeen);
        } else {
            const std::string& origin = session->originAddress;
            refused_.push_back({session->sessionName,
                                "is announced by " + one.sourceAddress + " and names " +
                                    (origin.empty() ? "nobody" : origin) +
                                    " as its origin: only that host's own announcement counts"});
        }
    }
    read_ = std::move(now);
}

std::optional<std::string> SessionReader::whyRefused(const std::string& name) const {
    for (const Refused& one : refused_) {
        if (one.name == name) return one.why;
    }
    return std::nullopt;
}

} // namespace AES67
