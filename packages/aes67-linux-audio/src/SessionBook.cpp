#include "SessionBook.h"

#include "NetworkEngine/SinkFollow.h"

namespace AES67::LinuxAudio {

void SessionBook::tick(Clock::time_point now) {
    if (!listener_ && now >= nextTry_) {
        nextTry_ = now + kRetryEvery;
        // A new one each time: one that failed is of no more use.
        auto listener = std::make_unique<SAPListener>();
        if (listener->initialize(interfaceIP_) && listener->start()) {
            listener_ = std::move(listener);
            error_.clear();
        } else {
            error_ = "cannot listen for announcements (SAP) on " + interfaceIP_;
        }
    }
    if (listener_) read(listener_->getDiscoveredStreams());
}

void SessionBook::read(const std::vector<SAPAnnouncement>& heard) {
    std::map<std::string, std::optional<SDPSession>> now;
    sessions_.clear();
    for (const SAPAnnouncement& one : heard) {
        // The same text may come from two hosts, and only one is its origin.
        const std::string& text = one.sessionDescription;
        auto known = now.find(text);
        if (known == now.end()) {
            const auto before = read_.find(text);
            known = now.emplace(text, before != read_.end() ? before->second
                                                            : SDPParser::parseString(text))
                        .first;
        }
        const std::optional<SDPSession>& session = known->second;
        if (session && isFromItsOrigin(*session, one.sourceAddress)) sessions_.push_back(*session);
    }
    read_ = std::move(now);
}

std::string SessionBook::whyMissing(const std::string& name) const {
    return !error_.empty() ? error_ : "no session \"" + name + "\" announced yet";
}

}  // namespace AES67::LinuxAudio
