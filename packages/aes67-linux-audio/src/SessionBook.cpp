#include "SessionBook.h"

#include "NetworkEngine/SinkFollow.h"

#include <algorithm>
#include <iterator>

namespace AES67::LinuxAudio {
namespace {

// Whether the same session is listed with a higher version: a changed
// description is announced under another hash (RFC 2974 sec 6), so the listener
// keeps the old one beside it until its time is over. The version tells which
// of a session's descriptions is the newest (RFC 4566 sec 5.2). An id of 0 is
// one the sender never chose, so there the name has to agree too.
//
// Only what is announced is compared, never what is in use: a device that begins
// its versions again after a restart is followed once its old entry is gone.
bool isOutdated(const SDPSession& session, const std::vector<SDPSession>& all) {
    return std::any_of(all.begin(), all.end(), [&](const SDPSession& other) {
        return other.sessionVersion > session.sessionVersion && sameOrigin(other, session) &&
               (session.sessionID != 0 || other.sessionName == session.sessionName);
    });
}

}  // namespace

void SessionBook::tick(Clock::time_point now) {
    if (!listener_ && now >= nextTry_) {
        nextTry_ = now + kRetryEvery;
        // A new one each time: one that failed is of no more use.
        auto listener = std::make_unique<SAPListener>();
        listener->remember(heard_);
        heard_ = listener->getDiscoveredStreams();  // less what has expired
        if (listener->initialize(interfaceIP_) && listener->start()) {
            listener_ = std::move(listener);
            error_.clear();
        } else {
            error_ = "cannot listen for announcements (SAP) on " + interfaceIP_;
        }
    }
    if (listener_) heard_ = listener_->getDiscoveredStreams();
    read(heard_);
}

void SessionBook::reopen() {
    if (listener_) heard_ = listener_->getDiscoveredStreams();
    listener_.reset();
    nextTry_ = {};
}

void SessionBook::read(const std::vector<SAPAnnouncement>& heard) {
    std::map<std::string, Reading> now;
    std::vector<SDPSession> all;
    refused_.clear();
    for (const SAPAnnouncement& one : heard) {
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
            all.push_back(*session);
        } else {
            const std::string& origin = session->originAddress;
            refused_.push_back({session->sessionName,
                                "is announced by " + one.sourceAddress + " and names " +
                                    (origin.empty() ? "nobody" : origin) +
                                    " as its origin: only that host's own announcement counts"});
        }
    }
    read_ = std::move(now);
    sessions_.clear();
    std::copy_if(all.begin(), all.end(), std::back_inserter(sessions_),
                 [&](const SDPSession& session) { return !isOutdated(session, all); });
}

std::string SessionBook::whyMissing(const std::string& name) const {
    if (!error_.empty()) return error_;
    for (const Refused& one : refused_) {
        if (one.name == name) return "\"" + name + "\" " + one.why;
    }
    return "no session \"" + name + "\" announced yet";
}

}  // namespace AES67::LinuxAudio
