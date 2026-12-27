#include "CaptureStream.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

/// At least this much in the ring besides the transmitter's packets, however
/// small the card's buffer.
constexpr double kMarginSeconds = 0.004;

/// And at most this much, however large it is.
constexpr size_t kMostMargin = kRingFrames / 4;

/// How long the level has to stay too high before it counts: a transmitter
/// that was held up catches up well within this.
constexpr double kSettleSeconds = 0.050;
constexpr double kMostExtraSeconds = 0.010;
constexpr int kTimesLevel = 2;

}  // namespace

CaptureStream::CaptureStream(Rings& rings, size_t firstRing, std::vector<size_t> cardChannels,
                             unsigned rate, size_t packetFrames)
    : rings_(rings),
      cardChannels_(std::move(cardChannels)),
      rate_(rate),
      packetFrames_(packetFrames) {
    for (size_t i = 0; i < cardChannels_.size(); ++i) ringNumbers_.push_back(firstRing + i);
}

void CaptureStream::prepare(const CardFormat& card) {
    card_ = card;
    outPerIn_ = static_cast<double>(rate_) / card.rate;
    // The transmitter does not wait: when this thread is late it lives on the
    // ring. The card's buffer says how late that may be, everything but one
    // period of it, so the ring holds as much. On top come two packets: the
    // transmitter takes a whole one, and the level swings by one around its
    // mean.
    const auto late = static_cast<size_t>(static_cast<double>(card.buffer - card.period) *
                                          outPerIn_);
    before_ = 2 * packetFrames_ +
              std::clamp(late, static_cast<size_t>(kMarginSeconds * rate_), kMostMargin);
    mostExtra_ = static_cast<size_t>(kMostExtraSeconds * rate_);
    const double block = static_cast<double>(card.period) * outPerIn_;

    resampler_.emplace(1.0 / outPerIn_, cardChannels_.size(), card.period);
    loop_.emplace(rate_, static_cast<double>(before_) + block,
                  static_cast<double>(packetFrames_));
    settlePeriods_ = 1 + static_cast<int>(kSettleSeconds * card.rate) / static_cast<int>(card.period);
    periodsOver_ = 0;
    const size_t maxOutput = 2 * static_cast<size_t>(std::ceil(block)) + 16;
    in_.assign(cardChannels_.size(), std::vector<float>(card.period));
    out_.assign(cardChannels_.size(), std::vector<float>(maxOutput));
    silence_.assign(static_cast<size_t>(loop_->target()), 0.0F);
    inPointers_.clear();
    outPointers_.clear();
    for (size_t i = 0; i < cardChannels_.size(); ++i) {
        inPointers_.push_back(in_[i].data());
        outPointers_.push_back(out_[i].data());
    }
    running_ = false;
    timesLevel_ = 0;
    meter_.target.store(static_cast<uint32_t>(before_));
}

void CaptureStream::restart() {
    if (running_) stop();
}

void CaptureStream::stop() {
    running_ = false;
    timesLevel_ = 0;
    meter_.running.store(false, std::memory_order_relaxed);
    meter_.restarts.fetch_add(1, std::memory_order_relaxed);
}

void CaptureStream::fillWithSilence(size_t level) {
    for (const size_t ring : ringNumbers_) {
        const size_t there = rings_[ring].available();
        if (there < level) rings_[ring].write(silence_.data(), level - there);
    }
}

bool CaptureStream::aligned() {
    const size_t first = rings_[ringNumbers_.front()].available();
    const bool level = std::all_of(ringNumbers_.begin(), ringNumbers_.end(), [&](size_t ring) {
        return rings_[ring].available() == first;
    });
    // A dry ring is level with the others and says nothing.
    timesLevel_ = level && first >= packetFrames_ ? timesLevel_ + 1 : 0;
    return timesLevel_ >= kTimesLevel;
}

void CaptureStream::take(const float* interleaved, size_t waiting) {
    if (!resampler_ || cardChannels_.empty()) return;

    size_t level = leastWaiting(rings_, ringNumbers_);
    meter_.fill.store(static_cast<uint32_t>(level), std::memory_order_relaxed);
    if (running_ && level < packetFrames_) stop();
    double total = static_cast<double>(level) + static_cast<double>(waiting) * outPerIn_;
    const bool tooMuch = total > loop_->target() + static_cast<double>(mostExtra_);
    periodsOver_ = tooMuch ? periodsOver_ + 1 : 0;
    if (running_ && periodsOver_ >= settlePeriods_) stop();

    size_t leaveOut = 0;
    if (!running_) {
        if (!aligned()) {
            fillWithSilence(static_cast<size_t>(loop_->target()));
            return;
        }
        // A card that holds more than this period needs less in the ring.
        const double wanted = loop_->target() - static_cast<double>(waiting) * outPerIn_;
        fillWithSilence(std::clamp(static_cast<size_t>(std::max(0.0, wanted)),
                                   packetFrames_ + (before_ - packetFrames_) / 2, before_));
        resampler_->reset();
        loop_->restart();
        running_ = true;
        meter_.running.store(true, std::memory_order_relaxed);
        level = leastWaiting(rings_, ringNumbers_);
        total = static_cast<double>(level) + static_cast<double>(waiting) * outPerIn_;
        // Nothing can be taken out of the rings here, but the first samples
        // can stay out of them, instead of the loop working it off for a minute.
        leaveOut = static_cast<size_t>(std::max(0.0, total - loop_->target()));
        total = std::min(total, loop_->target());
    }

    // Here the ring fills too fast when the card does, and reading the card's
    // samples faster gives fewer of the stream's: the same sign as when
    // playing.
    resampler_->setCorrection(
        loop_->update(total, static_cast<double>(card_.period) / card_.rate));
    meter_.driftPpm.store(static_cast<float>(-loop_->driftPpm()), std::memory_order_relaxed);

    for (size_t i = 0; i < cardChannels_.size(); ++i) {
        for (size_t frame = 0; frame < card_.period; ++frame) {
            in_[i][frame] = interleaved[frame * card_.channels + cardChannels_[i]];
        }
    }
    const size_t frames = std::min(resampler_->outputFor(card_.period), out_.front().size());
    resampler_->process(inPointers_.data(), card_.period, outPointers_.data(), frames);
    leaveOut = std::min(leaveOut, frames);
    for (size_t i = 0; i < ringNumbers_.size(); ++i) {
        rings_[ringNumbers_[i]].write(out_[i].data() + leaveOut, frames - leaveOut);
    }
}

}  // namespace AES67::LinuxAudio
