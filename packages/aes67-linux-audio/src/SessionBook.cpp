#include "SessionBook.h"

#include "Driver/SDPFields.h"
#include "NetworkEngine/Discovery/SAPSessionList.h"
#include "NetworkEngine/Discovery/SessionDirectory.h"
#include "NetworkEngine/SinkFollow.h"

#include <algorithm>

namespace AES67::LinuxAudio {
namespace {

// The listener keeps a session for an hour or more (RFC 2974 sec 4). A receiver
// goes by a name, and cannot wait that long to learn that it means another one
// now: so a host that announces one of the same name has given up the one it is
// silent about.
constexpr auto kGivenUpAfter = SessionDirectory::kHostTimeout;

// Whether the host of this session announces something else in its place.
//
// Another description of the same session is announced under another hash (RFC
// 2974 sec 5), so the listener has the old one beside it. That one is
// overtaken, unless its sender, with an id of 0, has gone back to it: the
// listener cannot tell that from two sessions until the other is silent.
//
// Another session of the same name is what a sender has that chose a new id
// when it restarted or was changed.
bool isSuperseded(const SAPAnnouncement& one, const std::vector<SAPAnnouncement>& all) {
    const bool isNamed = SDPFields::isMeaningfulSessionName(one.sessionName);
    return std::any_of(all.begin(), all.end(), [&](const SAPAnnouncement& other) {
        if (isNamed && other.lastSeen - one.lastSeen > kGivenUpAfter &&
            other.sourceAddress == one.sourceAddress && other.sessionName == one.sessionName) {
            return true;
        }
        return one.isOvertaken && !other.isOvertaken &&
               one.lastSeen - other.lastSeen <= kGivenUpAfter &&
               SAPSessionList::isOneSession(one, other);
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
    sessions_.clear();
    refused_.clear();
    for (const SAPAnnouncement& one : heard) {
        if (isSuperseded(one, heard)) continue;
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
