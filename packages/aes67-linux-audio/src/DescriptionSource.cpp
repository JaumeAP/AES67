#include "DescriptionSource.h"

#include "NetworkEngine/Discovery/SDPFetcher.h"
#include "NetworkEngine/SinkFollow.h"

#include <utility>

namespace AES67::LinuxAudio {

DescriptionSource::DescriptionSource(DescribedBy kind, std::string source, Announced announced)
    : kind_(kind), source_(std::move(source)), announced_(std::move(announced)) {}

std::optional<SDPSession> DescriptionSource::poll(const std::optional<SDPSession>& inUse,
                                                  bool heard, Clock::time_point now) {
    return kind_ == DescribedBy::Session ? fromAnnounced(inUse) : fromFetch(inUse, heard, now);
}

std::optional<SDPSession> DescriptionSource::fromAnnounced(
    const std::optional<SDPSession>& inUse) {
    note_.clear();
    for (const SDPSession& session : announced_()) {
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
