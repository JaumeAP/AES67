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
//
// Freestanding: no clock, no lock, no allocation. One thread at a time.
//
#pragma once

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
    static constexpr double kToleranceNs = 1'000'000.0;

    /// Two crystals of 100 ppm, and an NTP client moving one of them at the
    /// 500 ppm a kernel allows, are 700 ppm. A steeper line is a clock being
    /// pulled about, and is not locked to even if it is a straight one.
    static constexpr double kMaxRate = 1000e-6;

    static constexpr size_t kWindow = 8;
    static constexpr int kLockAfter = 8;
    static constexpr int kLoseAfter = 8;
    static constexpr int kStepAfter = 3;

    enum class Outcome {
        Agreed,
        LeftOut,  ///< too far from the line; it and the lock are as they were
        Stepped,  ///< started again from the last measurements
    };

    /// `offsetNs` measured at `timeNs` of the slave's clock. Any 64-bit values.
    Outcome add(int64_t timeNs, int64_t offsetNs) {
        if (line_.count() == 0 || within(line_, timeNs, offsetNs)) {
            line_.add(timeNs, offsetNs);
            elsewhere_.clear();
            const bool plausible =
                line_.count() < kWindow || std::abs(line_.slope()) <= kMaxRate;
            count(plausible);
            return Outcome::Agreed;
        }

        if (elsewhere_.count() != 0 && !within(elsewhere_, timeNs, offsetNs)) elsewhere_.clear();
        elsewhere_.add(timeNs, offsetNs);
        count(false);
        const bool stepped = elsewhere_.count() >= static_cast<size_t>(kStepAfter);
        if (!stepped && disagreed_ < kLoseAfter) return Outcome::LeftOut;

        line_ = elsewhere_;
        elsewhere_.clear();
        locked_ = false;
        agreed_ = static_cast<int>(line_.count());
        disagreed_ = 0;
        return Outcome::Stepped;
    }

    void reset() { *this = PTPOffsetTracker{}; }

    bool locked() const { return locked_; }

    /// The filtered offset at the last measurement that agreed; 0 before any.
    int64_t offsetNs() const { return line_.value(); }

    /// How fast the offset grows, in nanoseconds of offset for each of the
    /// slave's clock: 200e-6 for a slave 200 ppm fast. 0 until three
    /// measurements agree.
    double rate() const { return line_.slope(); }

    /// How well the line is followed: the standard deviation of the measured
    /// offsets around it. 0 until three measurements agree.
    int64_t deviationNs() const { return std::llround(line_.deviation()); }

private:
    class Line {
    public:
        void clear() { *this = Line{}; }
        size_t count() const { return count_; }
        double slope() const { return slope_; }
        double deviation() const { return deviation_; }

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
        /// the two are further apart than 64 bits hold.
        std::optional<double> distance(int64_t timeNs, int64_t offsetNs) const {
            int64_t dt = 0;
            int64_t dv = 0;
            if (__builtin_sub_overflow(timeNs, points_[newest_].timeNs, &dt) ||
                __builtin_sub_overflow(offsetNs, points_[newest_].offsetNs, &dv)) {
                return std::nullopt;
            }
            return static_cast<double>(dv) - fitted_ - slope_ * static_cast<double>(dt);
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
            deviation_ = 0.0;
            // Two points have a line, and any jitter between them is its slope.
            if (count_ < 3) return;

            const auto n = static_cast<double>(count_);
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

            double squares = 0.0;
            for (size_t i = 0; i < count_; ++i) {
                const double off = offsetOf(i) - (fitted_ + slope_ * timeOf(i));
                squares += off * off;
            }
            deviation_ = std::sqrt(squares / (n - 2.0));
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
        double deviation_{0.0};
    };

    static bool within(const Line& line, int64_t timeNs, int64_t offsetNs) {
        const std::optional<double> distance = line.distance(timeNs, offsetNs);
        return distance && std::abs(*distance) <= kToleranceNs;
    }

    void count(bool agrees) {
        if (agrees) {
            disagreed_ = 0;
            if (agreed_ < kLockAfter) ++agreed_;
            if (agreed_ >= kLockAfter) locked_ = true;
            return;
        }
        if (disagreed_ < kLoseAfter) ++disagreed_;
        if (!locked_) agreed_ = 0;
        if (disagreed_ >= kLoseAfter) {
            locked_ = false;
            agreed_ = 0;
        }
    }

    Line line_;
    Line elsewhere_;  ///< the last ones left out, while they agree with each other
    int agreed_{0};
    int disagreed_{0};
    bool locked_{false};
};

}  // namespace AES67
