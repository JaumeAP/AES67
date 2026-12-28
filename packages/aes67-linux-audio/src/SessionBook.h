//
// SessionBook.h
// AES67 Linux audio
//
// The sessions heard over SAP (RFC 2974), read. SAPListener keeps the text of
// each and gives it on asking; reading all of it again four times a second for
// every receiver would be work for nothing, so what was read is kept by its
// text.
//
#pragma once

#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/SAPListener.h"

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace AES67::LinuxAudio {

class SessionBook {
public:
    using Clock = std::chrono::steady_clock;

    /// How long it waits before it tries again to listen. The listener says
    /// what went wrong in the log every time.
    static constexpr std::chrono::seconds kRetryEvery{10};

    /// Listens on the interface with this address, from the first tick() on.
    explicit SessionBook(std::string interfaceIP) : interfaceIP_(std::move(interfaceIP)) {}

    /// Listens, if it does not yet, and reads what is new since the last time.
    void tick(Clock::time_point now);

    /// Listens on a new socket from the next tick() on, and keeps what was
    /// heard until its time is over. For an interface that was put back: see
    /// MulticastRejoiner.h for why the old socket does not do.
    void reopen();

    /// Takes these for all there is. An announcement counts only when it came
    /// from the host it names as its origin, and of one session's only the last
    /// that its host sent. Nor does a session that its host has been silent
    /// about for some announcements, while it announces another of that name.
    void read(const std::vector<SAPAnnouncement>& heard);

    const std::vector<SDPSession>& sessions() const { return sessions_; }

    /// Why there is no session of this name.
    std::string whyMissing(const std::string& name) const;

private:
    std::string interfaceIP_;
    std::string error_;  ///< why nothing is heard, empty while it listens
    SAPListener listener_;
    bool listening_{false};
    Clock::time_point nextTry_{};

    /// What the parser made of a description.
    struct Reading {
        std::optional<SDPSession> session;
        std::string refusal;  ///< why there is none
    };
    std::map<std::string, Reading> read_;
    std::vector<SDPSession> sessions_;

    /// Announced, and not taken.
    struct Refused {
        std::string name;
        std::string why;
    };
    std::vector<Refused> refused_;
};

}  // namespace AES67::LinuxAudio
