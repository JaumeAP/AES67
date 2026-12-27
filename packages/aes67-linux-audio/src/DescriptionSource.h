//
// DescriptionSource.h
// AES67 Linux audio
//
// Where a receiver has its session description from: SAP, by the session's
// name; a file; or a URL.
//
#pragma once

#include "Driver/SDPParser.h"
#include "Settings.h"

#include <chrono>
#include <functional>
#include <future>
#include <optional>
#include <string>
#include <vector>

namespace AES67::LinuxAudio {

class DescriptionSource {
public:
    using Clock = std::chrono::steady_clock;

    /// What was announced over SAP and is still.
    using Announced = std::function<const std::vector<SDPSession>&()>;

    /// How often a file or a URL that gave nothing is tried again.
    static constexpr std::chrono::seconds kRetryEvery{10};

    DescriptionSource(DescribedBy kind, std::string source, Announced announced);

    /// A description to change to, or nothing while the one in use stands.
    /// `inUse` is that one, if there is one, and `heard` whether its packets
    /// arrive: a file or a URL is only read again while they do not.
    std::optional<SDPSession> poll(const std::optional<SDPSession>& inUse, bool heard,
                                   Clock::time_point now);

    /// Why there is nothing, or nothing new.
    const std::string& note() const { return note_; }

private:
    std::optional<SDPSession> fromAnnounced(const std::optional<SDPSession>& inUse);
    std::optional<SDPSession> fromFetch(const std::optional<SDPSession>& inUse, bool heard,
                                        Clock::time_point now);

    struct Fetched {
        std::optional<SDPSession> session;
        std::string error;
    };
    static Fetched fetch(const std::string& source);

    DescribedBy kind_;
    std::string source_;
    Announced announced_;
    std::string note_;
    Clock::time_point nextFetch_{};
    std::future<Fetched> fetching_;
};

}  // namespace AES67::LinuxAudio
