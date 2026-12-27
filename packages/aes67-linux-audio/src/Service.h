//
// Service.h
// AES67 Linux audio
//
// Everything the configuration asks for, running: the cards, the clock and the
// streams. One thread, the control thread, owns it and calls tick() a few times
// a second; the audio and the network have threads of their own.
//
// The rules it keeps: a stream that fails fails alone; a card, an interface or
// a clock that is not there yet is waited for; and a new configuration touches
// only the streams it changes, unless it changes what they all stand on.
//
#pragma once

#include "Engines.h"
#include "ReceiverStream.h"
#include "Rings.h"
#include "SenderStream.h"
#include "SessionBook.h"
#include "Settings.h"
#include "StreamClock.h"
#include "StreamStatus.h"

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace AES67::LinuxAudio {

/// What sockets are bound to. An adapter that is taken out and put back may
/// have the same address and is another interface all the same: its index is
/// new, and what was opened on the old one sends nothing any more.
struct NetworkPlace {
    std::string address;  ///< IPv4, empty while it has none
    unsigned index{0};

    bool operator==(const NetworkPlace&) const = default;
};

/// What the service does not make itself, so that a test can bring its own.
struct ServiceParts {
    std::function<std::unique_ptr<PlaybackCard>(const CardSettings&)> playback;
    std::function<std::unique_ptr<CaptureCard>(const CardSettings&)> capture;
    std::function<std::unique_ptr<StreamClock>(const Settings&)> clock;
    std::function<NetworkPlace(const std::string&)> placeOf;  ///< of an interface
};

struct ServiceStatus {
    std::string interfaceName;
    std::string address;
    ClockStatus clock;
    std::optional<CardStatus> playback;
    std::optional<CardStatus> capture;
    std::vector<StreamStatus> receivers;
    std::vector<StreamStatus> senders;
};

class Service {
public:
    using Clock = std::chrono::steady_clock;

    Service(Settings settings, ServiceParts parts);
    ~Service();
    Service(const Service&) = delete;
    Service& operator=(const Service&) = delete;

    void tick(Clock::time_point now);

    /// Goes over to another configuration. Gives whether everything had to
    /// start again, and not only the streams that differ.
    bool apply(Settings settings);

    ServiceStatus status() const;

private:
    void openCards();
    void startNetwork();
    void stopNetwork();
    void matchReceivers();
    void matchSenders();
    std::vector<size_t> freeRings(size_t count) const;

    Settings settings_;
    ServiceParts parts_;
    NetworkPlace place_;

    // In this order: what comes later uses what comes before.
    std::unique_ptr<Rings> playbackRings_;
    std::unique_ptr<Rings> captureRings_;
    std::unique_ptr<PlaybackEngine> playback_;
    std::unique_ptr<CaptureEngine> capture_;
    std::unique_ptr<StreamClock> clock_;
    std::unique_ptr<SessionBook> book_;
    std::vector<std::unique_ptr<ReceiverStream>> receivers_;
    std::vector<std::unique_ptr<SenderStream>> senders_;
};

}  // namespace AES67::LinuxAudio
