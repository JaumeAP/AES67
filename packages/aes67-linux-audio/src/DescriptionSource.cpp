#include "DescriptionSource.h"

#include "NetworkEngine/Discovery/SDPFetcher.h"
#include "NetworkEngine/SinkFollow.h"

#include <utility>

namespace AES67::LinuxAudio {

DescriptionSource::DescriptionSource(DescribedBy kind, std::string source, const SessionBook* book)
    : kind_(kind), source_(std::move(source)), book_(book) {}

std::optional<SDPSession> DescriptionSource::poll(const std::optional<SDPSession>& inUse,
                                                  bool heard, Clock::time_point now) {
    return kind_ == DescribedBy::Session ? fromAnnounced(inUse) : fromFetch(inUse, heard, now);
}

std::optional<SDPSession> DescriptionSource::fromAnnounced(
    const std::optional<SDPSession>& inUse) {
    note_.clear();
    // The rules the driver's own receive streams follow by. What is in use may
    // not be the first of its name that is announced.
    if (inUse && isAmong(*inUse, book_->sessions())) return std::nullopt;
    const SDPSession* next = nullptr;
    for (const SDPSession& session : book_->sessions()) {
        if (!inUse) {
            if (session.sessionName == source_) return session;
            continue;
        }
        switch (evaluateSinkFollow(*inUse, session)) {
            case SinkFollowDecision::Follow: {
                // The session itself, changed, before another one of its name.
                const bool isItself = session.sessionID != 0 && sameOrigin(*inUse, session);
                if (next == nullptr || isItself) next = &session;
                break;
            }
            case SinkFollowDecision::Unchanged:
                break;
            case SinkFollowDecision::OtherOrigin:
                note_ = "a session of this name is announced by " + session.originAddress +
                        " as well, which is not where this one came from";
                break;
            case SinkFollowDecision::NotBound:
                break;
        }
    }
    if (next != nullptr) return asFollowedBy(*inUse, *next);
    if (!inUse) note_ = book_->whyMissing(source_);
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
