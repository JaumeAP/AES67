#include "ReceiverStream.h"

#include "Driver/SDPFields.h"
#include "NetworkEngine/RTP/PacketBudget.h"

#include <algorithm>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

constexpr std::chrono::seconds kStartEvery{5};

uint32_t packetFrames(const SDPSession& session) {
    return PacketBudget::framesPerPacket(session.sampleRate, session.ptimeUs, session.framecount);
}

/// Of the receiver's jitter buffer, one packet in each: what this program lets
/// it take, which with packets of 1 ms is a delay of two seconds.
constexpr size_t kMostSlots = 4096;

/// The receiver holds the delay in slots of one packet each, 256 of them
/// unless told otherwise, and needs as many again for what arrives early.
size_t jitterSlots(uint32_t delayFrames, uint32_t frames) {
    return std::clamp<size_t>(2 * static_cast<size_t>(delayFrames) / frames, 256, kMostSlots);
}

/// The longest delay there are slots for.
uint64_t mostDelayMs(uint32_t frames, uint32_t rate) {
    return kMostSlots / 2 * uint64_t{frames} * 1000 / rate;
}

}  // namespace

ReceiverStream::ReceiverStream(ReceiverSettings settings, const CardSettings& card,
                               PlaybackEngine& engine, Rings& rings, std::string interfaceIP,
                               const SessionBook* book)
    : settings_(std::move(settings)),
      asked_{card.rate, card.channels, SampleFormat::S32, card.period,
             card.bufferFor(card.period)},
      engine_(engine),
      rings_(rings),
      interfaceIP_(std::move(interfaceIP)),
      source_(settings_.describedBy, settings_.source, book) {}

ReceiverStream::~ReceiverStream() { stop(); }

void ReceiverStream::stop() {
    // The writer of the rings before their reader, and both before either is
    // destroyed.
    if (receiver_) receiver_->stop();
    if (playback_) engine_.remove(*playback_);
    receiver_.reset();
    playback_.reset();
}

void ReceiverStream::restart() {
    stop();
    nextStart_ = {};
}

std::optional<std::string> ReceiverStream::whyNot(const SDPSession& session) const {
    if (!SDPFields::isIPv4Literal(session.connectionAddress)) {
        return "it is sent to \"" + session.connectionAddress +
               "\", and only IPv4 addresses are received on";
    }
    if (session.encoding != "L16" && session.encoding != "L24") {
        return "its samples are " + session.encoding + ", and only L16 and L24 are played";
    }
    const uint32_t frames = packetFrames(session);
    if (session.sampleRate < 8000 || session.sampleRate > 192000 || frames == 0) {
        return "its sampling rate or packet time is not one to play: " +
               std::to_string(session.sampleRate) + " Hz, " + std::to_string(session.ptimeUs) +
               " us";
    }
    if (const uint64_t most = mostDelayMs(frames, session.sampleRate); settings_.delayMs > most) {
        return "\"delay_ms\" can be at most " + std::to_string(most) + " with its packets of " +
               std::to_string(frames) + " frames";
    }
    for (const ChannelRoute& route : settings_.routes) {
        if (route.streamChannel >= session.numChannels) {
            return "it has " + std::to_string(session.numChannels) +
                   " channels, and \"channels\" asks for number " +
                   std::to_string(route.streamChannel + 1);
        }
    }
    return PlaybackStream::whyNot(session.sampleRate, frames, card());
}

CardFormat ReceiverStream::card() const {
    const CardFormat real = engine_.status().format;
    return real.period != 0 ? real : asked_;
}

void ReceiverStream::start(Clock::time_point now) {
    nextStart_ = now + kStartEvery;
    const uint32_t frames = packetFrames(*session_);

    std::vector<size_t> channels;
    for (const ChannelRoute& route : settings_.routes) channels.push_back(route.deviceChannel);
    // No two receivers share a channel, and the last one that had these was
    // taken from the audio thread before this one was made.
    emptyRings(rings_, channels);
    playback_ = std::make_unique<PlaybackStream>(rings_, channels, session_->sampleRate, frames);
    if (!engine_.add(*playback_)) {
        playback_.reset();
        error_ = "no more streams can be played";
        return;
    }

    ChannelMapping mapping;
    mapping.streamID = StreamID::generate();
    mapping.streamName = settings_.name;
    mapping.streamChannelCount = session_->numChannels;
    mapping.deviceChannelCount = session_->numChannels;
    mapping.routes = settings_.routes;
    limits_ = PlaybackStream::limitsFor(session_->sampleRate, frames, card());
    const uint32_t delayFrames = settings_.delayMs * session_->sampleRate / 1000;
    receiver_ = std::make_unique<RTPReceiver>(*session_, mapping, rings_,
                                              jitterSlots(delayFrames, frames), interfaceIP_,
                                              delayFrames, limits_);
    if (!receiver_->start()) {
        stop();
        error_ = "cannot receive " + session_->connectionAddress + ":" +
                 std::to_string(session_->port) + " on " + interfaceIP_;
        return;
    }
    error_.clear();
}

void ReceiverStream::tick(Clock::time_point now) {
    const bool heard = receiver_ && receiver_->isConnected();
    if (auto session = source_.poll(session_, heard, now)) {
        stop();
        session_ = std::move(session);
        nextStart_ = now;
    }
    if (!session_) return;
    // Asked every time, because a card may turn out to be another than the one
    // that was asked for, and then only once it is open. The session is kept
    // although it is refused: it is what a later announcement is compared
    // with, so the same one is not taken for a new one.
    if (auto reason = whyNot(*session_)) {
        stop();
        error_ = std::move(*reason);
        nextStart_ = now;
        return;
    }
    // Made for the card that was asked for, and this is another.
    if (receiver_ && limits_ != PlaybackStream::limitsFor(session_->sampleRate,
                                                          packetFrames(*session_), card())) {
        restart();
    }
    if (!receiver_ && now >= nextStart_) start(now);
}

StreamStatus ReceiverStream::status() const {
    StreamStatus status;
    status.name = settings_.name;
    status.error = !error_.empty() ? error_ : source_.note();
    status.state = !session_ ? "waiting" : !receiver_ ? "failed" : "silent";
    if (session_) {
        status.address = session_->connectionAddress + ":" + std::to_string(session_->port);
        status.format = session_->encoding + "/" + std::to_string(session_->sampleRate) + "/" +
                        std::to_string(session_->numChannels) + ", " +
                        std::to_string(packetFrames(*session_)) + " frames";
    }
    if (!receiver_) return status;

    const StatisticsSnapshot counted = receiver_->getStatistics();
    if (receiver_->isConnected()) status.state = "receiving";
    status.packets = counted.packetsReceived;
    status.lost = counted.packetsLost;
    status.refused = counted.malformedPackets;
    status.late = counted.outOfOrderPackets;
    addMeter(status, playback_->meter());
    return status;
}

}  // namespace AES67::LinuxAudio
