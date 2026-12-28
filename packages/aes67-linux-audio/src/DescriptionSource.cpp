#include "DescriptionSource.h"

#include "NetworkEngine/Discovery/SDPFetcher.h"

#include <utility>

namespace AES67::LinuxAudio {

DescriptionSource::DescriptionSource(DescribedBy kind, std::string source, const SessionBook* book)
    : kind_(kind), source_(std::move(source)), book_(book) {}

std::optional<SDPSession> DescriptionSource::poll(const std::optional<SDPSession>& inUse,
                                                  const SinkAudio& audio, Clock::time_point now,
                                                  const WhyNot& whyNot) {
    if (kind_ == DescribedBy::Session) return fromAnnounced(inUse, audio, now, whyNot);
    return fromFetch(inUse, audio.state == SinkAudio::State::Arriving, now);
}

std::optional<SDPSession> DescriptionSource::fromAnnounced(const std::optional<SDPSession>& inUse,
                                                           const SinkAudio& audio,
                                                           Clock::time_point now,
                                                           const WhyNot& whyNot) {
    note_.clear();
    const bool isPlayed = inUse && !whyNot(*inUse);
    if (!isPlayed) {
        // With nothing that plays there is nothing to stay with, but for whose
        // session it is.
        const SDPSession* first = nullptr;
        for (const SDPSession& session : book_->sessions()) {
            if (session.sessionName != source_ ||
                (inUse && session.originAddress != inUse->originAddress)) {
                continue;
            }
            if (!whyNot(session)) {
                follower_ = {};
                return session;
            }
            if (first == nullptr) first = &session;
        }
        if (!inUse) {
            if (first != nullptr) return *first;
            note_ = book_->whyMissing(source_);
            return std::nullopt;
        }
    }
    // The rules the driver's own receive streams follow by.
    for (const SDPSession& next : follower_.next(*inUse, book_->sessions(), audio, now)) {
        const auto why = whyNot(next);
        // When the one in use is not played either, the reason that is given
        // has to be that of what is announced now.
        if (!why || !isPlayed) {
            follower_.moved(*inUse, next, now);
            return next;
        }
        if (note_.empty()) {
            note_ = "\"" + next.sessionName + "\" at " + next.connectionAddress + ":" +
                    std::to_string(next.port) + " is not followed: " + *why;
        }
    }
    if (!note_.empty() || isAmong(*inUse, book_->sessions())) return std::nullopt;
    for (const SDPSession& session : book_->sessions()) {
        if (evaluateSinkFollow(*inUse, session) == SinkFollowDecision::OtherOrigin) {
            note_ = "a session of this name is announced by " + session.originAddress +
                    " as well, which is not where this one came from";
        }
    }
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
