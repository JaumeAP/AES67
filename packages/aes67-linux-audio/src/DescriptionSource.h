//
// DescriptionSource.h
// AES67 Linux audio
//
// Where a receiver has its session description from: SAP, by the session's
// name; a file; or a URL.
//
#pragma once

#include "Driver/SDPParser.h"
#include "NetworkEngine/SinkFollow.h"
#include "SessionBook.h"
#include "Settings.h"

#include <chrono>
#include <functional>
#include <future>
#include <optional>
#include <string>

namespace AES67::LinuxAudio {

class DescriptionSource {
public:
    using Clock = std::chrono::steady_clock;

    /// How often a file or a URL that gave nothing is tried again.
    static constexpr std::chrono::seconds kRetryEvery{10};

    /// `book` has what is announced over SAP. Only a session's name is looked
    /// up in it: for a file or a URL it may be null.
    DescriptionSource(DescribedBy kind, std::string source, const SessionBook* book);

    /// Why a description cannot be played, or nothing when it can.
    using WhyNot = std::function<std::optional<std::string>(const SDPSession&)>;

    /// A description to change to, or nothing while the one in use stands.
    /// `inUse` is that one, if there is one, and `audio` what its packets say: a
    /// file or a URL is only read again while none arrive, and a session's name
    /// may be that of several (SinkFollower). Of those the first that can be
    /// played is taken. With none, and none in use, it is one that cannot, for
    /// whoever asks to say why.
    std::optional<SDPSession> poll(const std::optional<SDPSession>& inUse, const SinkAudio& audio,
                                   Clock::time_point now, const WhyNot& whyNot);

    /// Why there is nothing, or nothing new.
    const std::string& note() const { return note_; }

private:
    std::optional<SDPSession> fromAnnounced(const std::optional<SDPSession>& inUse,
                                            const SinkAudio& audio, Clock::time_point now,
                                            const WhyNot& whyNot);
    std::optional<SDPSession> fromFetch(const std::optional<SDPSession>& inUse, bool heard,
                                        Clock::time_point now);

    struct Fetched {
        std::optional<SDPSession> session;
        std::string error;
    };
    static Fetched fetch(const std::string& source);

    DescribedBy kind_;
    std::string source_;
    const SessionBook* book_;
    SinkFollower follower_;
    std::string note_;
    Clock::time_point nextFetch_{};
    std::future<Fetched> fetching_;
};

}  // namespace AES67::LinuxAudio
