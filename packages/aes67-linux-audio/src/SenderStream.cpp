#include "SenderStream.h"

#include "NetworkEngine/RTP/PacketBudget.h"
#include "NetworkEngine/RTP/RTPHeader.h"
#include "NetworkEngine/TxSession.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace AES67::LinuxAudio {
namespace {

constexpr std::chrono::seconds kStartEvery{5};

/// AF41, the class AES67 recommends for its media packets.
constexpr int kMediaDscp = 34;

/// The same stream has the same session id each time the program runs, so that
/// what follows it keeps following it: FNV-1a over what makes it that stream.
/// 32 bits, since not every receiver reads more.
uint64_t sessionIdOf(const SenderSettings& settings) {
    uint32_t hash = 2166136261U;
    for (const char c : settings.name + "/" + settings.address + ":" +
                            std::to_string(settings.port)) {
        hash = (hash ^ static_cast<unsigned char>(c)) * 16777619U;
    }
    return std::max<uint32_t>(hash, 1);
}

}  // namespace

SDPSession describeSender(const SenderSettings& settings, const std::string& interfaceIP,
                          int domain, const std::string& grandmaster, uint64_t version) {
    SDPSession session = announcedTxSession(settings.name, settings.address, settings.port,
                                            static_cast<uint16_t>(settings.channels.size()),
                                            settings.rate, kMediaDscp);
    session.encoding = settings.encoding;
    session.payloadType = RTP::payloadTypeFor(settings.encoding);
    session.ptimeUs = settings.ptimeUs;
    session.sessionID = sessionIdOf(settings);
    session.sessionVersion = version;
    session.originAddress = interfaceIP;
    session.ptpDomain = domain;
    session.ptpMasterMAC = grandmaster;
    SDPParser::nameOwnSource(session);
    return session;
}

SenderStream::SenderStream(SenderSettings settings, std::vector<size_t> ringNumbers,
                           CaptureEngine& engine, Rings& rings, std::string interfaceIP, int domain,
                           StreamClock& clock)
    : settings_(std::move(settings)),
      ringNumbers_(std::move(ringNumbers)),
      engine_(engine),
      rings_(rings),
      interfaceIP_(std::move(interfaceIP)),
      domain_(domain),
      clock_(clock) {}

SenderStream::~SenderStream() { stop(); }

void SenderStream::stop() {
    if (announcer_) announcer_->stop();  // withdraws it
    if (transmitter_) transmitter_->stop();
    if (capture_) engine_.remove(*capture_);
    announcer_.reset();
    transmitter_.reset();
    capture_.reset();
    counted_ = {};
    dead_ = false;
    announcement_.clear();
}

void SenderStream::announce(const std::string& grandmaster, Clock::time_point now) {
    // Seconds since 1970, as RFC 4566 sec 5.2 suggests, and one more than the
    // last when that was this same second.
    const auto seconds = static_cast<uint64_t>(systemNanoseconds() / 1'000'000'000);
    session_ = describeSender(settings_, interfaceIP_, domain_, grandmaster,
                              std::max(seconds, session_.sessionVersion + 1));
    announcement_ = SDPParser::generate(session_);
    // The announcer looks for changes every 30 s. A new one says this now,
    // after the old one has withdrawn what it said.
    if (announcer_) announcer_->stop();
    announcer_.reset();
    startAnnouncer(now);
}

void SenderStream::startAnnouncer(Clock::time_point now) {
    nextAnnouncer_ = now + kStartEvery;
    auto announcer = std::make_unique<SAPAnnouncer>();
    if (announcer->initialize(interfaceIP_) &&
        announcer->start([text = announcement_] { return std::vector<std::string>{text}; })) {
        announcer_ = std::move(announcer);
    }
}

void SenderStream::start(const ClockStatus& clock, Clock::time_point now) {
    error_.clear();
    const uint32_t frames = PacketBudget::framesPerPacket(settings_.rate, settings_.ptimeUs, 0);
    emptyRings(rings_, ringNumbers_);  // or what another stream left there goes out first
    capture_ = std::make_unique<CaptureStream>(rings_, ringNumbers_, settings_.channels,
                                               settings_.rate, frames);
    if (!engine_.add(*capture_)) {
        capture_.reset();
        error_ = "no more streams can be sent";
        return;
    }

    ChannelMapping mapping;
    mapping.streamID = StreamID::generate();
    mapping.streamName = settings_.name;
    mapping.streamChannelCount = static_cast<uint16_t>(settings_.channels.size());
    mapping.deviceChannelCount = mapping.streamChannelCount;
    for (size_t i = 0; i < ringNumbers_.size(); ++i) {
        mapping.routes.push_back(
            {static_cast<uint16_t>(i), static_cast<uint16_t>(ringNumbers_[i])});
    }
    transmitter_ = std::make_unique<RTPTransmitter>(
        describeSender(settings_, interfaceIP_, domain_, clock.grandmaster, 1), mapping, rings_,
        interfaceIP_, 0, kMediaDscp, clock_.reference());
    if (!transmitter_->start()) {
        stop();
        error_ = "cannot send to " + settings_.address + ":" + std::to_string(settings_.port) +
                 " from " + interfaceIP_;
        return;
    }
    announce(clock.grandmaster, now);
}

void SenderStream::tick(Clock::time_point now) {
    const ClockStatus clock = clock_.status();
    if (!transmitter_) {
        // A stamp that means nothing yet would be worse than none: what
        // receives it lines it up with the others by it. A locked clock has
        // none to give while it is in doubt whether a clock was set.
        if (clock.state != ClockState::Locked || now < nextStart_) return;
        if (!clock_.reference()()) return;
        nextStart_ = now + kStartEvery;
        start(clock, now);
        return;
    }
    const StatisticsSnapshot counted = transmitter_->getStatistics();
    if (counted.bytesSent != counted_.bytesSent) {
        dead_ = false;
    } else if (counted.malformedPackets != counted_.malformedPackets) {
        dead_ = true;
    }
    counted_ = counted;
    if (clock.grandmaster != session_.ptpMasterMAC) {
        announce(clock.grandmaster, now);
    } else if (!announcer_ && now >= nextAnnouncer_) {
        startAnnouncer(now);
    }
}

StreamStatus SenderStream::status() const {
    StreamStatus status;
    status.name = settings_.name;
    status.error = error_;
    status.address = settings_.address + ":" + std::to_string(settings_.port);
    const uint32_t frames = PacketBudget::framesPerPacket(settings_.rate, settings_.ptimeUs, 0);
    status.format = settings_.encoding + "/" + std::to_string(settings_.rate) + "/" +
                    std::to_string(settings_.channels.size()) + ", " + std::to_string(frames) +
                    " frames";
    if (!transmitter_) {
        status.state = error_.empty() ? "waiting" : "failed";
        if (error_.empty()) status.error = "no time from the clock yet: not locked, or in doubt";
        return status;
    }
    status.state = dead_ ? "failed" : "sending";
    if (dead_) {
        status.error = "the network takes none of its packets from " + interfaceIP_;
    } else if (!announcer_) {
        status.error = "sends, but cannot announce it over SAP on " + interfaceIP_;
    }
    const StatisticsSnapshot counted = transmitter_->getStatistics();
    const size_t packetBytes =
        frames * settings_.channels.size() * PacketBudget::bytesPerSample(settings_.encoding);
    if (packetBytes > 0) status.packets = counted.bytesSent / packetBytes;
    status.refused = counted.malformedPackets;  // what the network layer did not take
    addMeter(status, capture_->meter());
    return status;
}

}  // namespace AES67::LinuxAudio
