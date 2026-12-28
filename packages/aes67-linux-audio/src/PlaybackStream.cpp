#include "PlaybackStream.h"

#include "NetworkEngine/RTP/RingGuard.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

/// How late the receiver's thread may be while a clock steps.
constexpr double kLateSeconds = 0.0007;

struct Levels {
    size_t left;       ///< in the ring after a read, on average
    size_t block;      ///< a period of the card's, in the stream's frames
    size_t mostExtra;  ///< above the target, before RingGuard leaves packets out
};

std::optional<Levels> levelsFor(unsigned rate, size_t packetFrames, const CardFormat& card) {
    // The level goes half a packet up and down around its mean, and the mean
    // moves when a clock steps. With packets of 1 ms or less the usual margin is
    // enough for that; longer ones need more, and where RingGuard has no room
    // for the usual one it may be less, down to that.
    const auto moves = static_cast<size_t>(std::ceil(RateLoop::furthest(
        rate, RateLoop::stepFor(packetFrames, rate, card.period, card.rate))));
    const size_t swing = packetFrames / 2 + moves;
    const size_t least = swing + static_cast<size_t>(kLateSeconds * rate);
    const auto usual = static_cast<size_t>(LevelWatch::kMarginSeconds * rate);
    Levels levels{};
    levels.block = static_cast<size_t>(
        std::ceil(static_cast<double>(card.period) * rate / card.rate));
    const size_t room = RTP::RingGuard::roomFor(levels.block);
    const size_t others = packetFrames + levels.block + swing;
    if (others + least > room || room > kRingFrames) return std::nullopt;
    levels.left = packetFrames + std::max(least, std::min(usual, room - others));
    const size_t before = levels.left + levels.block;
    levels.mostExtra = std::max(moves, (room - before - packetFrames / 2) / 2);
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
    CardFormat other = card;
    for (other.period = 1024; other.period >= 16; other.period /= 2) {
        if (!levelsFor(rate, packetFrames, other)) continue;
        return reason + ". A \"period\" of " + std::to_string(other.period) + " would do";
    }
    return reason;
}

void PlaybackStream::prepare(const CardFormat& card) {
    card_ = card;
    inPerOut_ = static_cast<double>(rate_) / card.rate;
    running_ = false;
    resampler_.reset();
    const auto levels = levelsFor(rate_, packetFrames_, card);
    if (!levels || channels_.empty()) return;  // render() is silence from here on

    const double target =
        static_cast<double>(levels->left) + static_cast<double>(card.buffer) * inPerOut_;
    const double mostExtra = std::min(static_cast<double>(levels->mostExtra),
                                      LevelWatch::kMostExtraSeconds * rate_);
    resampler_ = BlockResampler::toCard(card.period, inPerOut_, channels_.size());
    loop_.emplace(rate_, target,
                  RateLoop::stepFor(packetFrames_, rate_, card.period, card.rate));
    watch_.emplace(card, target + mostExtra);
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
