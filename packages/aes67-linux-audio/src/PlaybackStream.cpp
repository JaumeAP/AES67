#include "PlaybackStream.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

constexpr double kMarginSeconds = 0.004;
constexpr double kMostExtraSeconds = 0.010;

/// How long the level has to stay too high before some is left out, and to
/// stay calm before a stream starts: a thread that was held up and now catches
/// up does so well within this.
constexpr double kSettleSeconds = 0.050;

/// See RingGuard.h: two of the reader's blocks, and 2048 frames at least.
constexpr size_t kGuardLeastRoom = 2048;

struct Levels {
    size_t left;      ///< in the ring after a read, on average
    size_t block;     ///< a period of the card's, in the stream's frames
    size_t headroom;  ///< between the ring's highest level and RingGuard
};

std::optional<Levels> levelsFor(unsigned rate, size_t packetFrames, const CardFormat& card) {
    Levels levels{};
    levels.left = packetFrames + static_cast<size_t>(kMarginSeconds * rate);
    levels.block = static_cast<size_t>(
        std::ceil(static_cast<double>(card.period) * rate / card.rate));
    const size_t room = std::max(kGuardLeastRoom, 2 * levels.block);
    const size_t highest = levels.left + levels.block + packetFrames;
    if (highest + packetFrames > room || room > kRingFrames) return std::nullopt;
    levels.headroom = room - highest;
    return levels;
}

}  // namespace

PlaybackStream::PlaybackStream(Rings& rings, std::vector<size_t> channels, unsigned rate,
                               size_t packetFrames)
    : rings_(rings),
      channels_(std::move(channels)),
      rate_(rate),
      packetFrames_(packetFrames) {}

std::optional<std::string> PlaybackStream::whyNot(unsigned rate, size_t packetFrames,
                                                  const CardFormat& card) {
    if (levelsFor(rate, packetFrames, card)) return std::nullopt;
    return "packets of " + std::to_string(packetFrames) + " frames and a card period of " +
           std::to_string(card.period) + " do not go together: the ring between them is too short";
}

void PlaybackStream::prepare(const CardFormat& card) {
    card_ = card;
    inPerOut_ = static_cast<double>(rate_) / card.rate;
    const Levels levels = levelsFor(rate_, packetFrames_, card)
                              .value_or(Levels{packetFrames_, card.period, 0});
    mostExtra_ = std::min(levels.headroom / 2, static_cast<size_t>(kMostExtraSeconds * rate_));

    // One period more than nominal: at most the correction and the rounding.
    const size_t maxInput = 2 * levels.block + FilterTable::kPhases / 8;
    resampler_.emplace(inPerOut_, channels_.size(), maxInput);
    loop_.emplace(rate_,
                  static_cast<double>(levels.left) + static_cast<double>(card.buffer) * inPerOut_,
                  static_cast<double>(packetFrames_));
    block_ = levels.block;
    settlePeriods_ = 1 + static_cast<int>(kSettleSeconds * card.rate) / static_cast<int>(card.period);
    periodsOver_ = 0;
    periodsCalm_ = 0;
    in_.assign(channels_.size(), std::vector<float>(maxInput));
    out_.assign(channels_.size(), std::vector<float>(card.period));
    inPointers_.clear();
    outPointers_.clear();
    for (size_t i = 0; i < channels_.size(); ++i) {
        inPointers_.push_back(in_[i].data());
        outPointers_.push_back(out_[i].data());
    }
    running_ = false;
    meter_.target.store(static_cast<uint32_t>(levels.left + levels.block));
}

void PlaybackStream::restart() {
    if (running_) stop();
}

void PlaybackStream::stop() {
    running_ = false;
    meter_.running.store(false, std::memory_order_relaxed);
    meter_.restarts.fetch_add(1, std::memory_order_relaxed);
}

bool PlaybackStream::wantsMore() const {
    // With a packet to spare: RingGuard takes a ring that is left with less for
    // one that ran dry, and fills it with silence. And the next correction may
    // ask for a few frames more than the last one did.
    return running_ && leastWaiting(rings_, channels_) <
                           resampler_->inputFor(card_.period) + packetFrames_ + 1 +
                               card_.period / 1000;
}

void PlaybackStream::readRings(size_t frames) {
    for (size_t i = 0; i < channels_.size(); ++i) rings_[channels_[i]].read(in_[i].data(), frames);
}

void PlaybackStream::discard(size_t frames) {
    while (frames > 0) {
        const size_t now = std::min(frames, in_.front().size());
        readRings(now);
        frames -= now;
    }
}

void PlaybackStream::render(float* interleaved, size_t queued) {
    if (!resampler_ || channels_.empty()) return;

    // The rings are written one after another, so for a moment some have a
    // packet the others do not: what all of them have is what there is, and
    // the same is read from each.
    size_t level = leastWaiting(rings_, channels_);
    meter_.fill.store(static_cast<uint32_t>(level), std::memory_order_relaxed);
    const double inCard = static_cast<double>(queued) * inPerOut_;
    double total = static_cast<double>(level) + inCard;

    const bool tooMuch = total > loop_->target() + static_cast<double>(mostExtra_);
    periodsOver_ = tooMuch ? periodsOver_ + 1 : 0;
    if (running_ && periodsOver_ >= settlePeriods_) stop();
    if (!running_) {
        if (total < loop_->target()) {
            periodsCalm_ = 0;
            return;
        }
        const auto extra = std::min(static_cast<size_t>(total - loop_->target()), level);
        discard(extra);
        level -= extra;
        total -= static_cast<double>(extra);
        // What was held up somewhere comes all at once: starting in the middle
        // of that would keep the rest of it as delay.
        periodsCalm_ = extra > block_ + packetFrames_ ? 0 : periodsCalm_ + 1;
        if (periodsCalm_ < settlePeriods_) return;
        periodsCalm_ = 0;
        resampler_->reset();
        loop_->restart();
        running_ = true;
        meter_.running.store(true, std::memory_order_relaxed);
    }

    resampler_->setCorrection(
        loop_->update(total, static_cast<double>(card_.period) / card_.rate));
    meter_.driftPpm.store(static_cast<float>(loop_->driftPpm()), std::memory_order_relaxed);

    const size_t needed = resampler_->inputFor(card_.period);
    if (needed > level) {
        stop();
        return;
    }
    readRings(needed);
    resampler_->process(inPointers_.data(), needed, outPointers_.data(), card_.period);
    for (size_t i = 0; i < channels_.size(); ++i) {
        for (size_t frame = 0; frame < card_.period; ++frame) {
            interleaved[frame * card_.channels + channels_[i]] = out_[i][frame];
        }
    }
}

}  // namespace AES67::LinuxAudio
