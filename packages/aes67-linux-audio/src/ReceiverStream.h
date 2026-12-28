//
// ReceiverStream.h
// AES67 Linux audio
//
// One entry of "receivers": finds out what to receive, receives it into the
// rings and has it played, and does so again when the description changes.
// Whatever is the matter with it stays with it. The control thread's.
//
#pragma once

#include "DescriptionSource.h"
#include "Engines.h"
#include "NetworkEngine/RTP/RTPReceiver.h"
#include "Rings.h"
#include "Settings.h"
#include "StreamStatus.h"

#include <chrono>
#include <memory>
#include <optional>
#include <string>

namespace AES67::LinuxAudio {

class ReceiverStream {
public:
    using Clock = std::chrono::steady_clock;

    /// `card` is what was asked for: a card that is not there yet does not
    /// keep a stream from being received.
    ReceiverStream(ReceiverSettings settings, const CardSettings& card, PlaybackEngine& engine,
                   Rings& rings, std::string interfaceIP, const SessionBook* book);
    ~ReceiverStream();
    ReceiverStream(const ReceiverStream&) = delete;
    ReceiverStream& operator=(const ReceiverStream&) = delete;

    void tick(Clock::time_point now);

    /// The next tick() receives the same session on a new socket. For an
    /// interface that was put back: the old socket would join its group there
    /// by itself within five seconds, but not any number of times (see
    /// MulticastRejoiner.h).
    void restart();

    const ReceiverSettings& settings() const { return settings_; }
    StreamStatus status() const;

private:
    void start(Clock::time_point now);
    void stop();

    /// The card as it is, or as it was asked for while it has never been open.
    CardFormat card() const;

    /// What keeps this session from being played here, or nothing.
    std::optional<std::string> whyNot(const SDPSession& session) const;

    ReceiverSettings settings_;
    CardFormat asked_;  ///< of the card, for as long as it has never been open
    PlaybackEngine& engine_;
    Rings& rings_;
    std::string interfaceIP_;
    DescriptionSource source_;

    std::optional<SDPSession> session_;
    std::string error_;
    Clock::time_point nextStart_{};
    std::unique_ptr<PlaybackStream> playback_;
    std::unique_ptr<RTPReceiver> receiver_;
    RTP::RingLimits limits_;  ///< what the receiver was made with
};

}  // namespace AES67::LinuxAudio
