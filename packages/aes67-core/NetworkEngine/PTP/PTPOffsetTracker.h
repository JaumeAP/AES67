//
// PTPOffsetTracker.h
// AES67 Core
//
// What a slave makes of the offsets it measures (IEEE 1588-2008 sec 11.2): the
// filtered one, how far the measured ones are from it, and whether they agree
// well enough to say that the slave is locked.
//
// The size of the offset is not looked at. A slave that never sets its host's
// clock only needs the difference to be known, and that is 37 s for a
// grandmaster on TAI and half a century for one that counts from zero at
// power-up. What makes a clock usable is that the next measurement can be told
// from the ones before.
//
//   - The filter is the line that fits the last kWindow measurements best,
//     read at the newest. An average lags a drift by half its window, which at
//     200 ppm and 8 Syncs a second is 87.5 us; a line does not lag.
//   - A measurement agrees when it is within kToleranceNs of where that line
//     puts it. One that does not is left out.
//   - kLockAfter that agree in a row lock it; kLoseAfter that do not, in a
//     row, unlock it.
//   - kStepAfter in a row that disagree with the line and agree with each other
//     are no jitter: one of the clocks was set. The filter starts again from
//     them, unlocked, and what came before the step is forgotten.
//   - Unless it is locked and they are only late, by less than kQueueingNs.
//     That is what a busy network or a busy host does to a Sync, and three in a
//     row are common. A clock set by so little looks the same at first, so those
//     are a step only when there have been kLoseAfter of them. The same goes
//     for early ones that the line's own error explains, which on a line
//     without jitter are none.
//   - From the third of those until it is settled the offset is in doubt, and
//     from the first when Syncs are kFarApartNs apart or more: there a third is
//     seconds away. The lock stays, as nothing says yet that it is wrong, and
//     whoever would act on a change of the offset waits.
//
// Freestanding: no clock, no lock, no allocation. One thread at a time.
//
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace AES67 {

class PTPOffsetTracker {
public:
    /// A software timestamp is late by what the scheduler and the interrupt
    /// took, some 0.25 ms at worst on a host that is not overloaded, at either
    /// end: 0.5 ms between two measurements. Until the line has a slope a
    /// drift adds to it: 200 ppm over the slowest Sync AES67-2018 allows, one
    /// every 2 s, is 0.4 ms. That is 0.9 ms. More than 1 ms is what a sender
    /// has to correct its RTP timestamps for (SenderTimestamp.h), so an offset
    /// that uncertain is no lock.
    ///
    /// The time a Sync spends in the queues of the network is not in that sum:
    /// it has no bound to add. What it makes late by more than this is left
    /// out, and kQueueingNs keeps it from being taken for a step.
    static constexpr double kToleranceNs = 1'000'000.0;

    /// The longest that queues are taken to hold a Sync up: the 1.2 ms of a
    /// full frame at 10 Mb/s, eight times over.
    static constexpr double kQueueingNs = 10'000'000.0;

    /// Two crystals of 100 ppm, and an NTP client moving one of them at the
    /// 500 ppm a kernel allows, are 700 ppm. A steeper line is a clock being
    /// pulled about, and is not locked to even if it is a straight one.
    ///
    /// The slope has an error of its own, which at 128 Syncs a second is
    /// 1000 ppm for 0.05 ms of jitter. A line is too steep when it is so by
    /// more than kErrors standard errors.
    static constexpr double kMaxRate = 1000e-6;
    static constexpr double kErrors = 3.0;

    /// Syncs this far apart leave the line little to say of its own slope: with
    /// 0.5 ms of jitter at one a second it is some 80 ppm out, and what a clock
    /// drifts from one Sync to the next takes a fifth of the tolerance. So the
    /// line is drawn out by the rate the clocks had over the last kRateMemory
    /// lines, as far as this one allows for it. Closer together, the drift
    /// between two is nothing and the jitter of that rate is not.
    static constexpr double kFarApartNs = 200'000'000.0;
    static constexpr int kRateMemory = 256;

    static constexpr size_t kWindow = 8;
    static constexpr int kLockAfter = 8;
    static constexpr int kLoseAfter = 8;
    static constexpr int kStepAfter = 3;

    static_assert(kStepAfter >= 3, "with two points any jitter between them is the slope");
    static_assert(kStepAfter < kLockAfter, "three that agree are a step before they are a lock");
    static_assert(kStepAfter < kLoseAfter, "a step is found before the lock is lost for lack of one");
    static_assert(kWindow >= kStepAfter, "what starts it again has to fit in the line");
    static_assert(kQueueingNs > kToleranceNs, "what is within the tolerance is not left out");

    enum class Outcome {
        Agreed,
        LeftOut,    ///< too far from the line; it and the lock are as they were
        Restarted,  ///< started again from the last measurements, unlocked
    };

    /// `offsetNs` measured at `timeNs` of the slave's clock. Any 64-bit values.
    Outcome add(int64_t timeNs, int64_t offsetNs) {
        const std::optional<double> distance = line_.distance(timeNs, offsetNs, usualRate_);
        if (line_.count() == 0 || within(distance)) {
            line_.add(timeNs, offsetNs);
            elsewhere_.clear();
            learnRate();
            count(line_.count() < kWindow || std::abs(line_.slopeNear(0.0)) <= kMaxRate);
            return Outcome::Agreed;
        }

        if (!within(elsewhere_.distance(timeNs, offsetNs, usualRate_))) elsewhere_.clear();
        elsewhere_.add(timeNs, offsetNs);
        // Late by what a queue can hold it up, or early by no more than the line
        // can be wrong: late ones that were within the tolerance lift it.
        const bool maybeJitter =
            locked() && distance && *distance < kQueueingNs &&
            *distance > -(kToleranceNs + kErrors * line_.errorAt(timeNs));
        count(false);
        const bool stepped =
            !maybeJitter && elsewhere_.count() >= static_cast<size_t>(kStepAfter);
        if (!stepped && disagreed_ < kLoseAfter) return Outcome::LeftOut;

        line_ = elsewhere_;
        elsewhere_.clear();
        // Never locked at once, not even with eight in it: another offset is
        // another lock, and the one before is seen to go.
        agreed_ = std::min(static_cast<int>(line_.count()), kLockAfter - 1);
        disagreed_ = 0;
        return Outcome::Restarted;
    }

    void reset() { *this = PTPOffsetTracker{}; }

    /// The count is full once it is locked and stays so until the lock is lost.
    bool locked() const { return agreed_ >= kLockAfter; }

    /// Locked, and the last kStepAfter or more agree with each other on another
    /// offset: all held up, or a clock was set. Until it is known which, the
    /// offset is not one to correct anything by. With Syncs far apart the last
    /// one is enough: a late one costs whoever waits a Sync or two, and
    /// waiting for the third would take longer than they allow
    /// (SenderTimestamp.h).
    bool inDoubt() const {
        return locked() &&
               elsewhere_.count() >= static_cast<size_t>(line_.farApart() ? 1 : kStepAfter);
    }

    /// The filtered offset at the last measurement that agreed; 0 before any.
    int64_t offsetNs() const { return line_.value(); }

    /// How fast the offset grows, in nanoseconds of offset for each of the
    /// slave's clock: 200e-6 for a slave 200 ppm fast. 0 until three
    /// measurements agree.
    double rate() const { return line_.slope(); }

    /// How well the line is followed: the standard deviation of the measured
    /// offsets around it. Nothing until three measurements agree: two are
    /// always on a line.
    std::optional<int64_t> deviationNs() const {
        if (line_.count() < 3) return std::nullopt;
        return std::llround(line_.deviation());
    }

private:
    class Line {
    public:
        void clear() { *this = Line{}; }
        size_t count() const { return count_; }
        double slope() const { return slope_; }
        /// Of the slopes the line can have, allowing for its error, the one
        /// closest to `rate`.
        double slopeNear(double rate) const {
            return std::clamp(rate, slope_ - kErrors * slopeError_, slope_ + kErrors * slopeError_);
        }
        /// Whether its Syncs are kFarApartNs apart or more.
        bool farApart() const { return spacingNs_ >= kFarApartNs; }
        double deviation() const { return deviation_; }
        /// The standard error of where the line is at `timeNs`, which grows
        /// with the distance from the middle of its points.
        double errorAt(int64_t timeNs) const {
            if (count_ < 3) return 0.0;
            const double away = less(timeNs, points_[newest_].timeNs) - meanTime_;
            return std::hypot(deviation_ / std::sqrt(static_cast<double>(count_)),
                              slopeError_ * away);
        }

        int64_t value() const {
            if (count_ == 0) return 0;
            int64_t value = 0;
            const int64_t newest = points_[newest_].offsetNs;
            return __builtin_add_overflow(newest, std::llround(fitted_), &value) ? newest : value;
        }

        void add(int64_t timeNs, int64_t offsetNs) {
            newest_ = (newest_ + 1) % kWindow;
            points_[newest_] = {timeNs, offsetNs};
            if (count_ < kWindow) ++count_;
            fit();
        }

        /// How far a measurement is from where the line has it, or nothing when
        /// the two are further apart than 64 bits hold. `usualRate` is what the
        /// clocks have had until now, 0 when nobody knows.
        std::optional<double> distance(int64_t timeNs, int64_t offsetNs, double usualRate) const {
            int64_t dt = 0;
            int64_t dv = 0;
            if (__builtin_sub_overflow(timeNs, points_[newest_].timeNs, &dt) ||
                __builtin_sub_overflow(offsetNs, points_[newest_].offsetNs, &dv)) {
                return std::nullopt;
            }
            // Only by the slope that is sure and that a clock can have: jitter
            // tilts the line, and an end of it drawn out by that tilt leaves the
            // measurements it has to agree with.
            // Of those, the one closest to the usual rate, or to none.
            const double slope =
                std::clamp(slopeNear(farApart() ? usualRate : 0.0), -kMaxRate, kMaxRate);
            return static_cast<double>(dv) - fitted_ - slope * static_cast<double>(dt);
        }

    private:
        struct Point {
            int64_t timeNs{0};
            int64_t offsetNs{0};
        };

        // Least squares. Everything is relative to the newest point: the times
        // and offsets themselves are around 1e18 ns, where a double steps by
        // 128, and their differences are small.
        void fit() {
            fitted_ = 0.0;
            slope_ = 0.0;
            slopeError_ = 0.0;
            deviation_ = 0.0;
            spacingNs_ = 0.0;
            // Two points have a line, and any jitter between them is its slope.
            if (count_ < 3) return;

            const auto n = static_cast<double>(count_);
            // The shortest gap: a Sync left out makes one longer.
            spacingNs_ = -timeOf(1);
            for (size_t i = 2; i < count_; ++i) {
                spacingNs_ = std::min(spacingNs_, timeOf(i - 1) - timeOf(i));
            }
            double meanT = 0.0;
            double meanV = 0.0;
            for (size_t i = 0; i < count_; ++i) {
                meanT += timeOf(i) / n;
                meanV += offsetOf(i) / n;
            }
            double tt = 0.0;
            double tv = 0.0;
            for (size_t i = 0; i < count_; ++i) {
                const double t = timeOf(i) - meanT;
                tt += t * t;
                tv += t * (offsetOf(i) - meanV);
            }
            slope_ = tt > 0.0 ? tv / tt : 0.0;
            fitted_ = meanV - slope_ * meanT;
            meanTime_ = meanT;

            double squares = 0.0;
            for (size_t i = 0; i < count_; ++i) {
                const double off = offsetOf(i) - (fitted_ + slope_ * timeOf(i));
                squares += off * off;
            }
            deviation_ = std::sqrt(squares / (n - 2.0));
            slopeError_ = tt > 0.0 ? deviation_ / std::sqrt(tt) : 0.0;
        }

        /// The i-th newest point. Each agreed with the one before, so these
        /// differences are small; wrapping only keeps nonsense defined.
        static double less(int64_t a, int64_t b) {
            return static_cast<double>(
                static_cast<int64_t>(static_cast<uint64_t>(a) - static_cast<uint64_t>(b)));
        }
        const Point& back(size_t i) const { return points_[(newest_ + kWindow - i) % kWindow]; }
        double timeOf(size_t i) const {
            return less(back(i).timeNs, points_[newest_].timeNs);
        }
        double offsetOf(size_t i) const {
            return less(back(i).offsetNs, points_[newest_].offsetNs);
        }

        std::array<Point, kWindow> points_{};
        size_t newest_{kWindow - 1};
        size_t count_{0};
        double fitted_{0.0};  ///< the line at the newest point, less that point
        double slope_{0.0};
        double meanTime_{0.0};  ///< of the points, less that of the newest
        double slopeError_{0.0};
        double deviation_{0.0};
        double spacingNs_{0.0};  ///< between the two points closest to each other
    };

    static bool within(const std::optional<double>& distance) {
        return distance && std::abs(*distance) <= kToleranceNs;
    }

    /// The mean of the slopes of all full lines, until there are kRateMemory of
    /// them, and then one that forgets. A step leaves it as it is: a clock that
    /// was set runs on the same crystal.
    ///
    /// A rate the line rules out is not remembered: a clock whose frequency was
    /// corrected has another one from then on, and the mean would hold on to
    /// the old one for kRateMemory lines. With 0.5 ms of queues that is 4 % of
    /// the lock in the ten minutes after a change of 500 ppm at one Sync a
    /// second; while the rate stays it costs less than 0.1 %, and 2 % with 1 ms.
    void learnRate() {
        if (line_.count() < kWindow) return;
        usualRate_ = std::clamp(line_.slopeNear(usualRate_), -kMaxRate, kMaxRate);
        if (ratesSeen_ < kRateMemory) ++ratesSeen_;
        usualRate_ += (std::clamp(line_.slope(), -kMaxRate, kMaxRate) - usualRate_) / ratesSeen_;
    }

    void count(bool agrees) {
        if (agrees) {
            disagreed_ = 0;
            if (agreed_ < kLockAfter) ++agreed_;
            return;
        }
        if (disagreed_ < kLoseAfter) ++disagreed_;
        if (!locked() || disagreed_ >= kLoseAfter) agreed_ = 0;
    }

    Line line_;
    Line elsewhere_;  ///< the last ones left out, while they agree with each other
    int agreed_{0};   ///< in a row until it is locked; kLockAfter while it is
    int disagreed_{0};
    double usualRate_{0.0};  ///< of the clocks, over many lines; 0 before the first
    int ratesSeen_{0};
};

}  // namespace AES67
