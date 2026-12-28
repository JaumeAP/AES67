#include "PlaybackStream.h"


#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

/// How late the receiver's thread may be while a clock steps.
constexpr double kLateSeconds = 0.0007;

/// All in the stream's frames.
struct Levels {
    double step;       ///< RateLoop::stepFor()
    size_t block;      ///< a period of the card's
    size_t left;       ///< in the ring after a read, on average
    size_t mostExtra;  ///< above the target, before that is worth an interruption
    size_t target;     ///< in ring and card together, before a read
    size_t room;       ///< what the ring may hold
};

std::optional<Levels> levelsFor(unsigned rate, size_t packetFrames, const CardFormat& card) {
    const double inPerOut = static_cast<double>(rate) / card.rate;
    Levels levels{};
    levels.step = RateLoop::stepFor(packetFrames, rate, card.period, card.rate);
    levels.block = static_cast<size_t>(std::ceil(static_cast<double>(card.period) * inPerOut));

    // How far the level may be from the target with nothing wrong: half a
    // packet up and down, its mean when a clock steps, and a thread that is
    // late. As much is kept free below and above. With packets of 1 ms or less
    // the usual margins are more than that.
    const size_t swing = packetFrames / 2 +
                         static_cast<size_t>(std::ceil(RateLoop::furthest(rate, levels.step))) +
                         static_cast<size_t>(kLateSeconds * rate);
    levels.left =
        packetFrames + std::max(swing, static_cast<size_t>(LevelWatch::kMarginSeconds * rate));
    levels.mostExtra =
        std::max(swing, static_cast<size_t>(LevelWatch::kMostExtraSeconds * rate));
    levels.target = levels.left + static_cast<size_t>(static_cast<double>(card.buffer) * inPerOut);

    // While the card's thread is late, what the card has played is in the ring
    // instead, up to all of it. A larger buffer than there is room for only
    // makes that less.
    const size_t least = levels.left + levels.block + levels.mostExtra + packetFrames;
    if (least > kRingFrames) return std::nullopt;
    levels.room =
        std::min(kRingFrames, levels.target + levels.block + levels.mostExtra + packetFrames);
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
    std::string reason = "packets of " + std::to_string(packetFrames) +
                         " frames and a card period of " + std::to_string(card.period) +
                         " do not go together: the ring between them is too short";
    // The nearest one: only a period that is too long is refused.
    CardFormat other = card;
    for (other.period = std::bit_floor(card.period); other.period >= CardSettings::kLeastPeriod;
         other.period /= 2) {
        if (!levelsFor(rate, packetFrames, other)) continue;
        return reason + ". A \"period\" of " + std::to_string(other.period) + " would do";
    }
    return reason;
}

RTP::RingLimits PlaybackStream::limitsFor(unsigned rate, size_t packetFrames,
                                                 const CardFormat& card) {
    const auto levels = levelsFor(rate, packetFrames, card);
    if (!levels) return {};
    return {levels->left, levels->room};
}

void PlaybackStream::prepare(const CardFormat& card) {
    card_ = card;
    inPerOut_ = static_cast<double>(rate_) / card.rate;
    running_ = false;
    resampler_.reset();
    const auto levels = levelsFor(rate_, packetFrames_, card);
    if (!levels || channels_.empty()) return;  // render() is silence from here on

    const auto target = static_cast<double>(levels->target);
    resampler_ = BlockResampler::toCard(card.period, inPerOut_, channels_.size());
    loop_.emplace(rate_, target, levels->step);
    watch_.emplace(card, target + static_cast<double>(levels->mostExtra));
    gate_.emplace(card, levels->block, levels->left);
    meter_.target.store(static_cast<uint32_t>(levels->left + levels->block));
}

void PlaybackStream::restart() {
    if (running_) stop();
}

void PlaybackStream::stop() {
    running_ = false;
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
    assert(frames <= resampler_->mostIn());
    for (size_t i = 0; i < channels_.size(); ++i) {
        rings_[channels_[i]].read(resampler_->in(i), frames);
    }
}

void PlaybackStream::discard(size_t frames) {
    while (frames > 0) {
        const size_t now = std::min(frames, resampler_->mostIn());
        readRings(now);
        frames -= now;
    }
}

void PlaybackStream::render(float* interleaved, size_t queued) {
    if (!resampler_) return;

    // The rings are written one after another, so for a moment some have a
    // packet the others do not: what all of them have is what there is, and
    // the same is read from each.
    size_t level = leastWaiting(rings_, channels_);
    meter_.fill.store(static_cast<uint32_t>(level), std::memory_order_relaxed);
    const double inCard = static_cast<double>(queued) * inPerOut_;
    double total = static_cast<double>(level) + inCard;

    if (watch_->tooHigh(total) && running_) stop();
    if (!running_) {
        const StartGate::Step step = gate_->next(total - loop_->target());
        const size_t extra = std::min(step.leaveOut, level);
        discard(extra);
        if (!step.start) return;
        level -= extra;
        total -= static_cast<double>(extra);
        resampler_->reset();
        loop_->restart();
        running_ = true;
    }

    resampler_->setCorrection(
        loop_->update(total, static_cast<double>(card_.period) / card_.rate));
    meter_.driftPpm.store(static_cast<float>(loop_->driftPpm()), std::memory_order_relaxed);

    const size_t needed = resampler_->inputFor(card_.period);
    if (needed > std::min(level, resampler_->mostIn())) {
        stop();
        return;
    }
    readRings(needed);
    resampler_->process(needed, card_.period);
    for (size_t i = 0; i < channels_.size(); ++i) {
        const float* samples = resampler_->out(i);
        for (size_t frame = 0; frame < card_.period; ++frame) {
            interleaved[frame * card_.channels + channels_[i]] = samples[frame];
        }
    }
}

}  // namespace AES67::LinuxAudio
