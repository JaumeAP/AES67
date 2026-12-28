//
// SessionBook.h
// AES67 Linux audio
//
// The sessions heard over SAP (RFC 2974) on one interface, for all the
// receivers: a listener, opened again when it has to be, and what SessionReader
// makes of what it hears.
//
#pragma once

#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/Discovery/SessionReader.h"

#include <chrono>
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

    /// Takes these for all that is announced now: see SessionReader.
    void read(const std::vector<SAPAnnouncement>& heard) { reader_.read(heard); }

    const std::vector<AnnouncedSession>& sessions() const { return reader_.sessions(); }

    /// Why there is no session of this name.
    std::string whyMissing(const std::string& name) const;

private:
    std::string interfaceIP_;
    std::string error_;  ///< why nothing is heard, empty while it listens
    SAPListener listener_;
    bool listening_{false};
    Clock::time_point nextTry_{};
    SessionReader reader_;
};

}  // namespace AES67::LinuxAudio
