#include "Service.h"

#include <algorithm>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

const std::vector<SDPSession> kNothingAnnounced;

/// Takes out the streams that `wanted` does not have as they are, and gives
/// the settings of those that are still to be made. The old go first: what
/// replaces them may need their channels.
template <typename Stream, typename Wanted>
std::vector<Wanted> missingAfterRemoving(std::vector<std::unique_ptr<Stream>>& streams,
                                         const std::vector<Wanted>& wanted) {
    std::erase_if(streams, [&](const auto& stream) {
        return std::find(wanted.begin(), wanted.end(), stream->settings()) == wanted.end();
    });
    std::vector<Wanted> missing;
    for (const Wanted& settings : wanted) {
        const bool there = std::any_of(streams.begin(), streams.end(), [&](const auto& stream) {
            return stream->settings() == settings;
        });
        if (!there) missing.push_back(settings);
    }
    return missing;
}

}  // namespace

Service::Service(Settings settings, ServiceParts parts)
    : settings_(std::move(settings)), parts_(std::move(parts)) {
    openCards();
}

Service::~Service() { stopNetwork(); }

void Service::openCards() {
    // The engines before the cards and rings of the last configuration go.
    playback_.reset();
    capture_.reset();
    if (settings_.playback) {
        playbackRings_ = makeRings();
        playback_ = std::make_unique<PlaybackEngine>(parts_.playback(*settings_.playback));
    }
    if (settings_.capture) {
        captureRings_ = makeRings();
        capture_ = std::make_unique<CaptureEngine>(parts_.capture(*settings_.capture));
    }
}

void Service::stopNetwork() {
    senders_.clear();
    receivers_.clear();
    book_.reset();
    clock_.reset();
}

void Service::startNetwork() {
    clock_ = parts_.clock(settings_);
    matchReceivers();
    matchSenders();
}

void Service::matchReceivers() {
    const bool bySession =
        std::any_of(settings_.receivers.begin(), settings_.receivers.end(),
                    [](const auto& one) { return one.describedBy == DescribedBy::Session; });
    if (bySession && !book_) book_ = std::make_unique<SessionBook>(place_.address);
    for (const auto& settings : missingAfterRemoving(receivers_, settings_.receivers)) {
        receivers_.push_back(std::make_unique<ReceiverStream>(
            settings, *settings_.playback, *playback_, *playbackRings_, place_.address,
            [this]() -> const std::vector<SDPSession>& {
                return book_ ? book_->sessions() : kNothingAnnounced;
            }));
    }
}

std::vector<size_t> Service::freeRings(size_t count) const {
    std::vector<bool> taken(std::tuple_size_v<Rings>);
    for (const auto& sender : senders_) {
        for (const size_t ring : sender->ringNumbers()) taken[ring] = true;
    }
    std::vector<size_t> free;
    for (size_t ring = 0; ring < taken.size() && free.size() < count; ++ring) {
        if (!taken[ring]) free.push_back(ring);
    }
    return free;
}

void Service::matchSenders() {
    // There are enough rings: the configuration has no more channels than that.
    for (const auto& settings : missingAfterRemoving(senders_, settings_.senders)) {
        senders_.push_back(std::make_unique<SenderStream>(
            settings, freeRings(settings.channels.size()), *capture_, *captureRings_,
            place_.address,
            settings_.clock.domain, *clock_));
    }
}

void Service::tick(Clock::time_point now) {
    if (playback_) playback_->tick(now);
    if (capture_) capture_->tick(now);

    // An address that goes is waited for: the streams stay as they are, and
    // join again when it is back. Another place is another matter.
    NetworkPlace place = parts_.placeOf(settings_.interfaceName);
    if (!place.address.empty() && place != place_) {
        stopNetwork();
        place_ = std::move(place);
        startNetwork();
    }
    if (!clock_) return;
    clock_->tick();
    if (book_) book_->tick(now);
    for (const auto& receiver : receivers_) receiver->tick(now);
    for (const auto& sender : senders_) sender->tick(now);
}

bool Service::apply(Settings settings) {
    const bool onlyStreams = settings_.sameButForStreams(settings);
    if (!onlyStreams) stopNetwork();
    settings_ = std::move(settings);
    if (!onlyStreams) {
        openCards();
        place_ = {};  // the next tick() starts the rest
        return true;
    }
    if (clock_) {
        matchReceivers();
        matchSenders();
    }
    return false;
}

ServiceStatus Service::status() const {
    ServiceStatus status;
    status.interfaceName = settings_.interfaceName;
    status.address = place_.address;
    if (clock_) {
        status.clock = clock_->status();
    } else {
        status.clock.note = settings_.interfaceName + " has no IPv4 address";
    }
    if (playback_) status.playback = playback_->status();
    if (capture_) status.capture = capture_->status();
    const std::string deaf = book_ ? book_->error() : "";
    for (const auto& receiver : receivers_) {
        StreamStatus one = receiver->status();
        // Why no session is found, which the receiver cannot know.
        if (!deaf.empty() && one.state == "waiting" &&
            receiver->settings().describedBy == DescribedBy::Session) {
            one.error = deaf;
        }
        status.receivers.push_back(std::move(one));
    }
    for (const auto& sender : senders_) status.senders.push_back(sender->status());
    return status;
}

}  // namespace AES67::LinuxAudio
