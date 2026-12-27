#include "DescriptionSource.h"

#include "NetworkEngine/Discovery/SDPFetcher.h"
#include "NetworkEngine/SinkFollow.h"

#include <algorithm>
#include <utility>

namespace AES67::LinuxAudio {

namespace {

// Whether the same session is listed with a higher version: a changed
// description is announced under another hash (RFC 2974 sec 6), so the listener
// keeps the old one beside it until its time is over. User name, session id and
// address of the o= line name a session, and the version tells which of its
// descriptions is the newest (RFC 4566 sec 5.2). An id of 0 is one the sender
// never chose, so there the name has to agree too.
//
// Only what is announced is compared, never what is in use: a device that begins
// its versions again after a restart is followed once its old entry is gone.
bool isOutdated(const SDPSession& session, const std::vector<SDPSession>& all) {
    return std::any_of(all.begin(), all.end(), [&](const SDPSession& other) {
        return other.sessionVersion > session.sessionVersion &&
               other.sessionID == session.sessionID &&
               other.originUsername == session.originUsername &&
               other.originAddress == session.originAddress &&
               (session.sessionID != 0 || other.sessionName == session.sessionName);
    });
}

}  // namespace

DescriptionSource::DescriptionSource(DescribedBy kind, std::string source, Announced announced)
    : kind_(kind), source_(std::move(source)), announced_(std::move(announced)) {}

std::optional<SDPSession> DescriptionSource::poll(const std::optional<SDPSession>& inUse,
                                                  bool heard, Clock::time_point now) {
    return kind_ == DescribedBy::Session ? fromAnnounced(inUse) : fromFetch(inUse, heard, now);
}

std::optional<SDPSession> DescriptionSource::fromAnnounced(
    const std::optional<SDPSession>& inUse) {
    note_.clear();
    const std::vector<SDPSession>& all = announced_();
    for (const SDPSession& session : all) {
        if (isOutdated(session, all)) continue;
        if (!inUse) {
            if (session.sessionName == source_) return session;
            continue;
        }
        // The rules the driver's own receive streams follow by.
        switch (evaluateSinkFollow(*inUse, session)) {
            case SinkFollowDecision::Follow:
                return asFollowedBy(*inUse, session);
            case SinkFollowDecision::Unchanged:
                note_.clear();
                return std::nullopt;
            case SinkFollowDecision::OtherOrigin:
                note_ = "a session of this name is announced by " + session.originAddress +
                        " as well, which is not where this one came from";
                break;
            case SinkFollowDecision::NotBound:
                break;
        }
    }
    if (!inUse) note_ = "no session \"" + source_ + "\" announced yet";
    return std::nullopt;
}

DescriptionSource::Fetched DescriptionSource::fetch(const std::string& source) {
    const SDPFetchResult result = SDPFetcher::fetch(source);
    if (!result.ok()) return {std::nullopt, result.error};
    std::string refusal;
    auto session = SDPParser::parseString(result.text, &refusal);
    if (!session) return {std::nullopt, "not a session description to use: " + refusal};
    return {std::move(session), ""};
}

std::optional<SDPSession> DescriptionSource::fromFetch(const std::optional<SDPSession>& inUse,
                                                       bool heard, Clock::time_point now) {
    // On a thread of its own: a server that does not answer takes three
    // seconds to say so, and every other stream is waiting for this one.
    if (!fetching_.valid()) {
        if (heard || now < nextFetch_) return std::nullopt;
        nextFetch_ = now + kRetryEvery;
        fetching_ = std::async(std::launch::async, fetch, source_);
        return std::nullopt;
    }
    if (fetching_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
        return std::nullopt;
    }
    Fetched fetched = fetching_.get();
    note_ = fetched.error;
    if (!fetched.session) return std::nullopt;
    if (inUse && sameTransport(*inUse, *fetched.session) &&
        inUse->numChannels == fetched.session->numChannels) {
        return std::nullopt;
    }
    return fetched.session;
}

}  // namespace AES67::LinuxAudio
