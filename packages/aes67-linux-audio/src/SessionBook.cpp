#include "SessionBook.h"

#include "NetworkEngine/Discovery/SessionDirectory.h"
#include "NetworkEngine/SinkFollow.h"

#include <algorithm>

namespace AES67::LinuxAudio {
namespace {

struct Announced {
    SDPSession session;
    std::chrono::steady_clock::time_point lastSeen;
};

// An id of 0 is one the sender never chose, so there the name has to agree too.
bool isSameSession(const SDPSession& a, const SDPSession& b) {
    return sameOrigin(a, b) && (a.sessionID != 0 || a.sessionName == b.sessionName);
}

// Whether another description of the session has been heard since, and this one
// not for some announcements.
bool isSilent(const Announced& one, const std::vector<Announced>& all) {
    return std::any_of(all.begin(), all.end(), [&](const Announced& other) {
        return isSameSession(one.session, other.session) &&
               other.lastSeen - one.lastSeen > SessionDirectory::kHostTimeout;
    });
}

// A changed description is announced under another hash (RFC 2974 sec 6), so the
// listener keeps the old one beside it until its time is over. One that has gone
// silent is not the one that counts, and of the rest the version tells which is
// the newest (RFC 4566 sec 5.2): so a device that begins its versions again
// after a restart is followed once the higher one has been silent for a while.
//
// Only what is announced is compared, never what is in use.
bool isOutdated(const Announced& one, const std::vector<Announced>& all) {
    return isSilent(one, all) ||
           std::any_of(all.begin(), all.end(), [&](const Announced& other) {
               return other.session.sessionVersion > one.session.sessionVersion &&
                      isSameSession(one.session, other.session) && !isSilent(other, all);
           });
}

}  // namespace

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
    std::vector<Announced> all;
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
            all.push_back({*session, one.lastSeen});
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
    for (const Announced& one : all) {
        if (!isOutdated(one, all)) sessions_.push_back(one.session);
    }
}

std::string SessionBook::whyMissing(const std::string& name) const {
    if (!error_.empty()) return error_;
    for (const Refused& one : refused_) {
        if (one.name == name) return "\"" + name + "\" " + one.why;
    }
    return "no session \"" + name + "\" announced yet";
}

}  // namespace AES67::LinuxAudio
