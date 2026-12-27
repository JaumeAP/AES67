#include "Service.h"

#include <algorithm>
#include <iostream>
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
    if (bySession && !book_) {
        book_ = std::make_unique<SessionBook>();
        if (!book_->open(address_)) {
            std::cerr << "cannot listen for announcements (SAP) on " << address_ << '\n';
        }
    }
    for (const auto& settings : missingAfterRemoving(receivers_, settings_.receivers)) {
        receivers_.push_back(std::make_unique<ReceiverStream>(
            settings, *settings_.playback, *playback_, *playbackRings_, address_,
            [this]() -> const std::vector<SDPSession>& {
                return book_ ? book_->sessions() : kNothingAnnounced;
            }));
    }
}

std::optional<size_t> Service::freeRings(size_t count) const {
    std::vector<bool> taken(std::tuple_size_v<Rings>);
    for (const auto& sender : senders_) {
        std::fill_n(taken.begin() + static_cast<std::ptrdiff_t>(sender->firstRing()),
                    sender->settings().channels.size(), true);
    }
    const auto at = std::search_n(taken.begin(), taken.end(), static_cast<long>(count), false);
    if (at == taken.end()) return std::nullopt;
    return static_cast<size_t>(at - taken.begin());
}

void Service::matchSenders() {
    const auto make = [&](const SenderSettings& settings, size_t firstRing) {
        return std::make_unique<SenderStream>(settings, firstRing, *capture_, *captureRings_,
                                              address_, settings_.clock.domain, *clock_);
    };
    for (const auto& settings : missingAfterRemoving(senders_, settings_.senders)) {
        if (const auto first = freeRings(settings.channels.size())) {
            senders_.push_back(make(settings, *first));
            continue;
        }
        // Enough rings, the configuration saw to that, but not side by side:
        // from the start, in order, they fit.
        senders_.clear();
        size_t next = 0;
        for (const SenderSettings& each : settings_.senders) {
            senders_.push_back(make(each, next));
            next += each.channels.size();
        }
        return;
    }
}

void Service::tick(Clock::time_point now) {
    if (playback_) playback_->tick(now);
    if (capture_) capture_->tick(now);

    // An address that goes is waited for: the streams stay as they are, and
    // join again when it is back. Another one is another place to be.
    const std::string address = parts_.addressOf(settings_.interfaceName);
    if (!address.empty() && address != address_) {
        stopNetwork();
        address_ = address;
        startNetwork();
    }
    if (!clock_) return;
    clock_->tick();
    if (book_) book_->tick();
    for (const auto& receiver : receivers_) receiver->tick(now);
    for (const auto& sender : senders_) sender->tick(now);
}

bool Service::apply(Settings settings) {
    const bool onlyStreams = settings_.sameButForStreams(settings);
    if (!onlyStreams) stopNetwork();
    settings_ = std::move(settings);
    if (!onlyStreams) {
        openCards();
        address_.clear();  // the next tick() starts the rest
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
    status.address = address_;
    if (clock_) {
        status.clock = clock_->status();
    } else {
        status.clock.note = settings_.interfaceName + " has no IPv4 address";
    }
    if (playback_) status.playback = playback_->status();
    if (capture_) status.capture = capture_->status();
    for (const auto& receiver : receivers_) status.receivers.push_back(receiver->status());
    for (const auto& sender : senders_) status.senders.push_back(sender->status());
    return status;
}

}  // namespace AES67::LinuxAudio
