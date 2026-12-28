#include "SessionBook.h"

#include "NetworkEngine/SinkFollow.h"

namespace AES67::LinuxAudio {

void SessionBook::tick(Clock::time_point now) {
    if (!listening_ && now >= nextTry_) {
        nextTry_ = now + kRetryEvery;
        listening_ = listener_.initialize(interfaceIP_) && listener_.start();
        error_ = listening_ ? "" : "cannot listen for announcements (SAP) on " + interfaceIP_;
    }
    read(listener_.getDiscoveredStreams());
}

void SessionBook::reopen() {
    listener_.stop();
    listening_ = false;
    nextTry_ = {};
}

void SessionBook::read(const std::vector<SAPAnnouncement>& heard) {
    std::map<std::string, Reading> now;
    sessions_.clear();
    refused_.clear();
    for (const SAPAnnouncement& one : heard) {
        // The listener keeps it for an hour or more (RFC 2974 sec 4), beside
        // what its host announces now.
        if (one.isOvertaken) continue;
        // The same text may come from two hosts, and only one is its origin.
        const std::string& text = one.sessionDescription;
        auto known = now.find(text);
        if (known == now.end()) {
            const auto before = read_.find(text);
            known = now.emplace(text, before != read_.end() ? before->second : Reading{}).first;
            if (before == read_.end()) {
                known->second.session = SDPParser::parseString(text, &known->second.refusal);
            }
        }
        const auto& [session, refusal] = known->second;
        if (!session) {
            refused_.push_back({one.sessionName, "cannot be used: " + refusal});
        } else if (isFromItsOrigin(*session, one.sourceAddress)) {
            sessions_.push_back(*session);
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

std::string SessionBook::whyMissing(const std::string& name) const {
    if (!error_.empty()) return error_;
    for (const Refused& one : refused_) {
        if (one.name == name) return "\"" + name + "\" " + one.why;
    }
    return "no session \"" + name + "\" announced yet";
}

}  // namespace AES67::LinuxAudio
