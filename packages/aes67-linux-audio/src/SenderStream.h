//
// SenderStream.h
// AES67 Linux audio
//
// One entry of "senders": waits for the clock, sends what the card captures
// and announces it over SAP. The control thread's.
//
#pragma once

#include "Engines.h"
#include "NetworkEngine/Discovery/SAPAnnouncer.h"
#include "NetworkEngine/RTP/RTPTransmitter.h"
#include "Rings.h"
#include "Settings.h"
#include "StreamClock.h"
#include "StreamStatus.h"

#include <chrono>
#include <memory>
#include <string>
#include <vector>

namespace AES67::LinuxAudio {

/// The description a sender is announced with. `grandmaster` empty for a
/// clock nobody has named, and then the description names none either.
/// `version` is to grow with every change (RFC 4566 sec 5.2).
SDPSession describeSender(const SenderSettings& settings, const std::string& interfaceIP,
                          int domain, const std::string& grandmaster, uint64_t version);

class SenderStream {
public:
    using Clock = std::chrono::steady_clock;

    /// The rings of these numbers, one for each channel, are this stream's.
    SenderStream(SenderSettings settings, std::vector<size_t> ringNumbers, CaptureEngine& engine,
                 Rings& rings, std::string interfaceIP, int domain, StreamClock& clock);
    ~SenderStream();
    SenderStream(const SenderStream&) = delete;
    SenderStream& operator=(const SenderStream&) = delete;

    void tick(Clock::time_point now);

    const SenderSettings& settings() const { return settings_; }
    const std::vector<size_t>& ringNumbers() const { return ringNumbers_; }
    StreamStatus status() const;

    /// What is announced, empty while nothing is.
    const std::string& announcement() const { return announcement_; }

private:
    void start(const ClockStatus& clock, Clock::time_point now);
    void stop();
    void announce(const std::string& grandmaster, Clock::time_point now);
    void startAnnouncer(Clock::time_point now);

    SenderSettings settings_;
    std::vector<size_t> ringNumbers_;
    CaptureEngine& engine_;
    Rings& rings_;
    std::string interfaceIP_;
    int domain_;
    StreamClock& clock_;

    SDPSession session_;
    std::string announcement_;
    std::string error_;
    Clock::time_point nextStart_{};
    std::unique_ptr<CaptureStream> capture_;
    std::unique_ptr<RTPTransmitter> transmitter_;
    StatisticsSnapshot counted_;  ///< by the transmitter, as of the last tick
    bool dead_{false};            ///< nothing it sent since has gone out
    std::unique_ptr<SAPAnnouncer> announcer_;  ///< null when it did not start
    Clock::time_point nextAnnouncer_{};
};

}  // namespace AES67::LinuxAudio
