//
// TestStreams.cpp
// AES67 Linux audio
//
// A stream between its rings and a card, in simulated time: the other end of
// the rings is what RTPReceiver and RTPTransmitter do with them, a packet at a
// time at the network's clock. What is asked is a sine that comes out whole,
// and channels that stay together.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "CaptureStream.h"
#include "Engines.h"
#include "NetworkEngine/RTP/RingGuard.h"
#include "PlaybackStream.h"
#include "Settings.h"
#include "StreamSlots.h"
#include "support/Sine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace AES67::LinuxAudio;
using namespace AES67::LinuxAudio::Test;

namespace {

constexpr double kRate = 48000.0;

CardFormat cardOf(unsigned rate, unsigned channels, size_t period) {
    return {rate, channels, SampleFormat::S32, period, 3 * period};
}

/// RingGuard as the receiver of such a stream has it.
AES67::RTP::RingGuard guardFor(unsigned rate, size_t packet, const CardFormat& card) {
    return AES67::RTP::RingGuard(kRingFrames, PlaybackStream::limitsFor(rate, packet, card));
}

/// A different part of a time that is at most `most`, each time it is asked.
class Uneven {
public:
    explicit Uneven(double most) : most_(most) {}
    double next() { return most_ * static_cast<double>(random_()) / 4294967296.0; }

private:
    double most_;
    std::mt19937 random_{1};
};

/// RTPReceiver's side of the rings: a sine on every channel, each channel with
/// its own sign so that a swap shows.
struct Sender {
    Rings& rings;
    std::vector<size_t> channels;
    size_t packet;
    double rate{kRate};
    double ppm{0.0};
    size_t position{0};
    double next{0.0};
    int interruptions{0};
    AES67::RTP::RingGuard guard{};
    Uneven late{0.0};  ///< of its packets, which keep their order
    double held{0.0};
    double burst{0.0};  ///< when not 0, what is due comes this often, all at once

    double due() const {
        return (burst > 0.0 ? std::ceil(next / burst) * burst : next) + held;
    }
    void until(double now) {
        std::vector<float> samples(packet);
        for (; due() <= now; held = late.next()) {
            const auto step = guard.next(rings[channels.front()].available(), packet);
            if (step.drop || step.silence > 0) ++interruptions;
            const std::vector<float> silence(step.silence);
            for (const size_t channel : channels) {
                rings[channel].write(silence.data(), silence.size());
            }
            for (size_t c = 0; !step.drop && c < channels.size(); ++c) {
                for (size_t i = 0; i < packet; ++i) {
                    samples[i] = (c % 2 ? -1.0F : 1.0F) *
                                 sineAt(1000.0, rate, static_cast<double>(position + i));
                }
                rings[channels[c]].write(samples.data(), packet);
            }
            position += packet;
            next += static_cast<double>(packet) / (rate * (1.0 + ppm * 1e-6));
        }
    }
};

/// RTPTransmitter's side: a packet from each ring in turn, silence for what is
/// not there.
struct Transmitter {
    Rings& rings;
    size_t firstRing;
    size_t channels;
    size_t packet;
    double ppm{0.0};
    double next{0.0};
    int dry{0};
    std::vector<std::vector<float>> heard{};
    Uneven late{0.0};  ///< of its thread
    double held{0.0};
    double rate{kRate};

    void until(double now) {
        heard.resize(channels);
        std::vector<float> samples(packet);
        for (; next + held <= now; held = late.next()) {
            for (size_t c = 0; c < channels; ++c) {
                const size_t got = rings[firstRing + c].read(samples.data(), packet);
                std::fill(samples.begin() + static_cast<std::ptrdiff_t>(got), samples.end(), 0.0F);
                if (got < packet) ++dry;
                heard[c].insert(heard[c].end(), samples.begin(), samples.end());
            }
            next += static_cast<double>(packet) / (rate * (1.0 + ppm * 1e-6));
        }
    }
};

std::vector<float> lastSecond(const std::vector<float>& signal, size_t frames = 48000) {
    return {signal.end() - static_cast<std::ptrdiff_t>(frames), signal.end()};
}

bool sounds(const std::vector<float>& signal) {
    return std::any_of(signal.begin(), signal.end(), [](float sample) { return sample != 0.0F; });
}

}  // namespace

/// Simulated minutes or hours in one thread. The thread sanitizer has nothing to
/// find there and takes half an hour over it, so CMakeLists.txt leaves them out
/// of its build and of no other.
const doctest::test_suite kLong("simulated-long");

TEST_CASE("Ten minutes at 100 ppm: the sine comes out whole and nothing interrupts it" * kLong) {
    for (const double ppm : {100.0, -100.0}) {
        auto rings = makeRings();
        const CardFormat card = cardOf(48000, 4, 256);
        Sender sender{*rings, {1, 3}, 48, kRate, ppm};
        sender.guard = guardFor(48000, 48, card);
        PlaybackStream stream(*rings, {1, 3}, 48000, 48);
        stream.prepare(card);

        std::vector<float> interleaved(256 * 4);
        std::vector<float> left;
        std::vector<float> right;
        const int periods = 600 * 48000 / 256;
        for (int period = 0; period < periods; ++period) {
            sender.until(period * 256 / kRate);
            std::fill(interleaved.begin(), interleaved.end(), 0.0F);
            stream.render(interleaved.data(), 512);
            if (period < periods - 200) continue;
            for (size_t i = 0; i < 256; ++i) {
                left.push_back(interleaved[4 * i + 1]);
                right.push_back(interleaved[4 * i + 3]);
                REQUIRE(interleaved[4 * i] == 0.0F);      // not this stream's
                REQUIRE(interleaved[4 * i + 2] == 0.0F);
            }
        }
        CHECK(sender.interruptions == 0);
        CHECK(stream.meter().restarts.load() == 0);
        CHECK(std::abs(stream.meter().driftPpm.load() - ppm) < 2.0);
        const SineFit fit = worstTenth(lastSecond(left), 1000.0 * (1.0 + ppm * 1e-6), kRate);
        MESSAGE(ppm << " ppm: THD+N " << fit.residual << " dB with the loop at work");
        CHECK(std::abs(fit.level - 0.5) < 0.001);
        CHECK(fit.residual < -150.0);
        for (size_t i = 0; i < left.size(); ++i) REQUIRE(right[i] == -left[i]);
    }
}

TEST_CASE("A 96 kHz stream on a 44.1 kHz card") {
    auto rings = makeRings();
    Sender sender{*rings, {0, 1}, 96, 96000.0, 40.0};
    sender.guard = guardFor(96000, 96, cardOf(44100, 2, 256));
    PlaybackStream stream(*rings, {0, 1}, 96000, 96);
    stream.prepare(cardOf(44100, 2, 256));
    std::vector<float> interleaved(512);
    std::vector<float> left;
    for (int period = 0; period < 60 * 44100 / 256; ++period) {
        sender.until(period * 256 / 44100.0);
        std::fill(interleaved.begin(), interleaved.end(), 0.0F);
        stream.render(interleaved.data(), 512);
        for (size_t i = 0; i < 256; ++i) left.push_back(interleaved[2 * i]);
    }
    CHECK(sender.interruptions == 0);
    CHECK(stream.meter().restarts.load() == 0);
    const SineFit fit = worstTenth(lastSecond(left, 44100), 1000.0 * (1.0 + 40e-6), 44100.0);
    MESSAGE("THD+N " << fit.residual << " dB after a minute");
    CHECK(std::abs(fit.level - 0.5) < 0.001);
    CHECK(fit.residual < -148.0);
}

TEST_CASE("A sender that stops is silence, and comes back at the level it had") {
    auto rings = makeRings();
    Sender sender{*rings, {0}, 48};
    sender.guard = guardFor(48000, 48, cardOf(48000, 1, 256));
    PlaybackStream stream(*rings, {0}, 48000, 48);
    stream.prepare(cardOf(48000, 1, 256));
    std::vector<float> out(256);
    int period = 0;
    const auto run = [&](int periods, bool sending) {
        for (int i = 0; i < periods; ++i, ++period) {
            const double now = period * 256 / kRate;
            if (sending) sender.until(now);
            std::fill(out.begin(), out.end(), 0.0F);
            stream.render(out.data(), 512);
        }
    };
    run(2000, true);
    REQUIRE(sounds(out));
    run(100, false);
    CHECK_FALSE(sounds(out));
    CHECK(stream.meter().restarts.load() == 1);

    sender.next = period * 256 / kRate;
    run(2000, true);
    CHECK(sounds(out));
    CHECK(stream.meter().restarts.load() == 1);
    // One packet and 4 ms left after a read, a period before it.
    CHECK(std::abs(static_cast<int>(stream.meter().fill.load()) - (48 + 192 + 256)) <= 48);
}

TEST_CASE("A card that stood still does not leave its delay behind") {
    auto rings = makeRings();
    Sender sender{*rings, {0}, 48};
    sender.guard = guardFor(48000, 48, cardOf(48000, 1, 256));
    PlaybackStream stream(*rings, {0}, 48000, 48);
    stream.prepare(cardOf(48000, 1, 256));
    std::vector<float> out(256);
    double now = 0.0;
    for (int i = 0; i < 1000; ++i, now += 256 / kRate) {
        sender.until(now);
        stream.render(out.data(), 512);
    }
    now += 0.030;  // 1440 frames
    for (int i = 0; i < 40; ++i, now += 256 / kRate) {
        sender.until(now);
        std::fill(out.begin(), out.end(), 0.0F);
        stream.render(out.data(), 512);
    }
    CHECK(stream.meter().restarts.load() == 1);
    CHECK(sounds(out));
    CHECK(stream.meter().fill.load() < 48 + 192 + 256 + 96);
}

TEST_CASE("A sender that was held up and catches up costs the gap and no delay") {
    auto rings = makeRings();
    Sender sender{*rings, {0}, 48};
    sender.guard = guardFor(48000, 48, cardOf(48000, 1, 256));
    PlaybackStream stream(*rings, {0}, 48000, 48);
    stream.prepare(cardOf(48000, 1, 256));
    std::vector<float> out(256);
    double now = 0.0;
    const auto run = [&](int periods, double behind) {
        for (int i = 0; i < periods; ++i, now += 256 / kRate) {
            sender.until(now - behind);
            std::fill(out.begin(), out.end(), 0.0F);
            stream.render(out.data(), 512);
        }
    };
    run(1000, 0.0);
    REQUIRE(sounds(out));
    // 25 ms behind, and then what was missing in two halves.
    run(3, 0.025);
    run(1, 0.012);
    run(200, 0.0);
    CHECK(stream.meter().restarts.load() == 1);
    CHECK(sounds(out));
    CHECK(stream.meter().fill.load() < 48 + 192 + 256 + 96);
}

namespace {

/// A card in steps of a millisecond, one each time it is asked what it still
/// has, with the sender of its only stream on the same clock: `behind` seconds
/// behind for a tenth of a second.
class SteppedCard final : public PlaybackCard {
public:
    SteppedCard(Sender& sender, double behind) : sender_(sender), behind_(behind) {}

    bool open(std::string&) override { return true; }
    void close() override {}
    const CardFormat& format() const override { return format_; }
    std::string lastError() const override { return ""; }
    CardWait wait(int) override {
        if (now_ > 1.6) {
            finished.store(true);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return CardWait::Timeout;
        }
        while (queued() + 256.0 > 1024.0) step();
        return CardWait::Ready;
    }
    size_t waiting() override {
        step();
        return static_cast<size_t>(std::max(0.0, queued()));
    }
    bool write(const float* samples) override {
        written_ += 256.0;
        last.assign(samples, samples + 256);
        return true;
    }

    std::atomic<bool> finished{false};
    std::vector<float> last;  ///< what was written last
    double least{1024.0};

private:
    double queued() const { return 1024.0 + written_ - now_ * kRate; }
    void step() {
        now_ += 0.001;
        sender_.until(now_ > 1.0 && now_ < 1.1 ? std::max(1.0, now_ - behind_) : now_);
        least = std::min(least, queued());
    }

    Sender& sender_;
    double behind_;
    CardFormat format_{48000, 1, SampleFormat::S32, 256, 1024};
    double now_{0.0};
    double written_{0.0};
};

/// How often the stream was interrupted when its packets were `late` seconds
/// late, by itself or by RingGuard, which takes a ring with less than a packet
/// left for one that has run dry.
int interruptedBy(double late) {
    auto rings = makeRings();
    Sender sender{*rings, {0}, 48};
    sender.guard = guardFor(48000, 48, {48000, 1, SampleFormat::S32, 256, 1024});
    auto owned = std::make_unique<SteppedCard>(sender, late);
    SteppedCard& card = *owned;
    PlaybackStream stream(*rings, {0}, 48000, 48);
    PlaybackEngine engine(std::move(owned));
    REQUIRE(engine.add(stream));
    engine.tick(CardRunner::Clock::now());
    REQUIRE(engine.running());
    while (!card.finished.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    engine.stop();
    CHECK(card.least > 0.0);
    CHECK(sounds(card.last));
    return static_cast<int>(stream.meter().restarts.load()) + sender.interruptions;
}

}  // namespace

TEST_CASE("Late packets are waited for as long as the card still has something to play") {
    // 240 frames in the ring on average, of which a packet stays, and 768 in
    // the card when a period is due, of which a period and 2 ms stay: 608
    // frames, 12.7 ms, less half a packet and the millisecond this goes by.
    for (int ms = 0; ms <= 11; ++ms) CHECK(interruptedBy(ms * 0.001) == 0);
    CHECK(interruptedBy(0.040) > 0);
}

TEST_CASE("A stream whose card reads more at a time than a ring holds is refused with a way out") {
    // 192 kHz for a card at 48: four of the stream's frames for each of its own.
    const auto reason = PlaybackStream::whyNot(192000, 192, cardOf(48000, 2, 4096));
    REQUIRE(reason);
    CHECK(reason->find("packets of 192") != std::string::npos);
    CHECK(reason->find("\"period\" of 2048 would do") != std::string::npos);
    // A period between two powers of two: the next one below that goes.
    const auto other = PlaybackStream::whyNot(192000, 768, cardOf(44100, 2, 4000));
    REQUIRE(other);
    CHECK(other->find("\"period\" of 2048 would do") != std::string::npos);
}

TEST_CASE("On a card that turned out not to go with the packets a stream is silent") {
    // What was asked for goes, and what the card made of it does not.
    REQUIRE_FALSE(PlaybackStream::whyNot(192000, 192, cardOf(48000, 1, 2048)));
    const CardFormat card = cardOf(48000, 1, 4096);
    REQUIRE(PlaybackStream::whyNot(192000, 192, card));
    auto rings = makeRings();
    PlaybackStream stream(*rings, {0}, 192000, 192);
    stream.prepare(card);
    (*rings)[0].write(std::vector<float>(8000, 0.5F).data(), 8000);
    std::vector<float> out(4096);
    for (int period = 0; period < 20; ++period) {
        stream.render(out.data(), 8192);
        REQUIRE(std::all_of(out.begin(), out.end(), [](float s) { return s == 0.0F; }));
    }
}

TEST_CASE("A tone that two loops at their limit pull the same way is still measured as whole") {
    // 1000 ppm each and 100 of either card.
    for (const double tone : {1000.0, 1700.0}) {
        for (const double ppm : {2200.0, -2200.0}) {
            CAPTURE(tone);
            CAPTURE(ppm);
            std::vector<float> heard(4800);
            for (size_t i = 0; i < heard.size(); ++i) {
                heard[i] = sineAt(tone * (1.0 + ppm * 1e-6), 48000, static_cast<double>(i));
            }
            const SineFit whole = fitSine(heard, tone, kRate);
            CHECK(whole.residual < -120.0);
            CHECK(std::abs((whole.frequency / tone - 1.0) * 1e6 - ppm) < 0.1);
            // And one sample less is not.
            heard.erase(heard.begin() + 2400);
            CHECK(fitSine(heard, tone, kRate).residual > -45.0);
        }
    }
}

TEST_CASE("There is room for a stream on every channel a card can have") {
    StreamSlots<int> slots;
    std::vector<int> streams(Settings::kMostChannels);
    for (int& one : streams) REQUIRE(slots.add(&one));
    int oneMore = 0;
    CHECK_FALSE(slots.add(&oneMore));
    slots.remove(&streams[5]);
    CHECK(slots.add(&oneMore));
}

TEST_CASE("What the card captures is sent whole, ten minutes at 100 ppm" * kLong) {
    for (const double ppm : {100.0, -100.0}) {
        auto rings = makeRings();
        Transmitter transmitter{*rings, 8, 2, 48, ppm};
        CaptureStream stream(*rings, {8, 9}, {2, 0}, 48000, 48);
        stream.prepare(cardOf(48000, 3, 256));
        std::vector<float> interleaved(256 * 3);
        const int periods = 600 * 48000 / 256;
        int dryAtStart = 0;
        for (int period = 1; period <= periods; ++period) {
            transmitter.until(period * 256 / kRate);
            for (size_t i = 0; i < 256; ++i) {
                const float sample = sineAt(1000.0, kRate, (period - 1) * 256.0 +
                                                               static_cast<double>(i));
                interleaved[3 * i + 2] = sample;
                interleaved[3 * i] = -sample;
            }
            stream.take(interleaved.data(), 256);
            if (period == 100) dryAtStart = transmitter.dry;
        }
        CHECK(transmitter.dry == dryAtStart);
        CHECK(stream.meter().restarts.load() == 0);
        CHECK(std::abs(stream.meter().driftPpm.load() - ppm) < 2.0);
        const auto left = lastSecond(transmitter.heard[0]);
        const auto right = lastSecond(transmitter.heard[1]);
        // The transmitter's second is shorter when its clock is faster.
        const SineFit fit = worstTenth(left, 1000.0 / (1.0 + ppm * 1e-6), kRate);
        MESSAGE(ppm << " ppm: THD+N " << fit.residual << " dB with the loop at work");
        CHECK(std::abs(fit.level - 0.5) < 0.001);
        CHECK(fit.residual < -150.0);
        for (size_t i = 0; i < left.size(); ++i) REQUIRE(right[i] == -left[i]);
    }
}

namespace {

/// Two clocks, and two threads that wake late, by a different time each time.
struct Conditions {
    size_t packet;
    size_t period;
    double ppm;  ///< how much faster the network's clock is
    double ppmAfter;
    double stepAt;
    double cardLate;     ///< at most, in seconds
    double networkLate;  ///< the same
    double seconds;
    unsigned rate{48000};      ///< the stream's
    unsigned cardRate{48000};
    double burst{0.0};         ///< the sender's, see there

    CardFormat card() const { return cardOf(cardRate, 1, period); }
};

struct Outcome {
    std::vector<float> signal{};  ///< of the last two minutes, when playing
    double startedAt{-1.0};       ///< when the first sound came
    int interruptions{0};         ///< by either side, since then
};

/// The frame a card is at each time its thread has woken for the next period.
class CardThread {
public:
    explicit CardThread(const Conditions& with)
        : period_(with.period), late_(with.cardLate * with.cardRate) {}
    size_t wake() {
        due_ += static_cast<double>(period_);
        at_ = std::max(at_, due_ + late_.next());
        return static_cast<size_t>(at_);
    }

private:
    size_t period_;
    Uneven late_;
    double due_{0.0};
    double at_{0.0};
};

Outcome played(const Conditions& with) {
    auto rings = makeRings();
    const CardFormat card = with.card();
    Sender sender{*rings, {0}, with.packet, static_cast<double>(with.rate), with.ppm};
    sender.late = Uneven(with.networkLate);
    sender.burst = with.burst;
    sender.guard = guardFor(with.rate, with.packet, card);
    PlaybackStream stream(*rings, {0}, with.rate, with.packet);
    stream.prepare(card);
    CardThread thread(with);
    std::vector<float> out(with.period);
    Outcome outcome;
    int atStart = 0;
    size_t written = card.buffer;
    for (size_t at = thread.wake(); static_cast<double>(at) < with.seconds * with.cardRate;
         at = thread.wake()) {
        const double now = static_cast<double>(at) / with.cardRate;
        if (now >= with.stepAt) sender.ppm = with.ppmAfter;
        sender.until(now);
        for (; written + with.period <= at + card.buffer; written += with.period) {
            std::fill(out.begin(), out.end(), 0.0F);
            stream.render(out.data(), written > at ? written - at : 0);
            if (outcome.startedAt < 0.0 && sounds(out)) {
                outcome.startedAt = now;
                atStart = sender.interruptions;
            }
            if (now > with.seconds - 120.0) {
                outcome.signal.insert(outcome.signal.end(), out.begin(), out.end());
            }
        }
    }
    outcome.interruptions =
        sender.interruptions - atStart + static_cast<int>(stream.meter().restarts.load());
    return outcome;
}

Outcome captured(const Conditions& with) {
    auto rings = makeRings();
    Transmitter transmitter{*rings, 0, 1, with.packet, with.ppm};
    transmitter.rate = with.rate;
    transmitter.late = Uneven(with.networkLate);
    CaptureStream stream(*rings, {0}, {0}, with.rate, with.packet);
    stream.prepare(with.card());
    CardThread thread(with);
    std::vector<float> in(with.period);
    Outcome outcome;
    int atStart = 0;
    size_t taken = 0;
    for (size_t at = thread.wake(); static_cast<double>(at) < with.seconds * with.cardRate;
         at = thread.wake()) {
        const double now = static_cast<double>(at) / with.cardRate;
        if (now >= with.stepAt) transmitter.ppm = with.ppmAfter;
        transmitter.until(now);
        if (outcome.startedAt < 0.0 && sounds(transmitter.heard[0])) {
            outcome.startedAt = now;
            atStart = transmitter.dry;
        }
        for (; taken + with.period <= at; taken += with.period) {
            for (size_t i = 0; i < with.period; ++i) {
                in[i] = sineAt(1000.0, with.cardRate, static_cast<double>(taken + i));
            }
            stream.take(in.data(), at - taken);
        }
    }
    outcome.interruptions =
        transmitter.dry - atStart + static_cast<int>(stream.meter().restarts.load());
    return outcome;
}

struct Lateness {
    double card;     ///< at most, in seconds
    double network;
};
constexpr Lateness kLateness[] = {{0.0, 0.0}, {0.0002, 0.0}, {0.002, 0.0005}, {0.0005, 0.001}};

/// Of 48 kHz, 0.125 to 4 ms. At 44.1 a packet has as many frames (AES67-2018 sec
/// 7.2), and at higher rates it lasts as long.
constexpr size_t kPackets[] = {6, 12, 48, 192};
size_t packetAt(size_t of48, unsigned rate) { return rate > 48000 ? of48 * rate / 48000 : of48; }

constexpr unsigned kStreamRates[] = {44100, 48000, 88200, 96000, 192000};
constexpr unsigned kCardRates[] = {44100, 48000, 96000};

/// A step of 200 ppm. Up when playing is down when capturing: a ring runs dry
/// when the network becomes the slower one there, and the faster one here.
void checkStep(size_t packet, size_t period, double ppm, const Lateness& late,
               unsigned rate = 48000, unsigned cardRate = 48000) {
    CAPTURE(packet);
    CAPTURE(period);
    CAPTURE(ppm);
    CAPTURE(late.card);
    CAPTURE(late.network);
    CAPTURE(rate);
    CAPTURE(cardRate);
    Conditions with{packet, period, ppm, -ppm, 350.0, late.card, late.network, 440.0,
                    rate, cardRate};
    REQUIRE_FALSE(PlaybackStream::whyNot(rate, packet, with.card()));
    const Outcome out = played(with);
    CHECK(out.startedAt >= 0.0);
    CHECK(out.interruptions == 0);
    std::swap(with.ppm, with.ppmAfter);
    const Outcome in = captured(with);
    CHECK(in.startedAt >= 0.0);
    CHECK(in.interruptions == 0);
}

void wholeGrid(size_t packet, unsigned cardRate) {
    for (const unsigned rate : {44100U, 48000U, 96000U, 192000U}) {
        for (const size_t period : {64, 128, 256, 512, 960, 1024}) {
            for (const double ppm : {100.0, -100.0}) {
                for (const Lateness& late : kLateness) {
                    checkStep(packetAt(packet, rate), period, ppm, late, rate, cardRate);
                }
            }
        }
    }
}

}  // namespace

TEST_CASE("A clock that steps 200 ppm interrupts nothing" * kLong) {
    // Out of the grid below: the short rings, the long packets, a level that
    // stands half a packet high for minutes, and rates that are not the card's.
    checkStep(6, 64, 100.0, kLateness[2]);
    checkStep(192, 64, 100.0, kLateness[3]);
    checkStep(192, 960, -100.0, kLateness[0]);
    checkStep(24, 256, -100.0, kLateness[3], 192000, 48000);
    checkStep(384, 1024, -100.0, kLateness[3], 96000, 48000);
}

// All of it, some ten minutes for each: TestAudiodStreams -ns -tc="The whole grid*"
#define WHOLE_GRID(ms, packet, khz, rate)                                              \
    TEST_CASE("The whole grid with packets of " ms " ms on a card at " khz " kHz" *    \
              doctest::skip()) {                                                       \
        wholeGrid(packet, rate);                                                       \
    }
WHOLE_GRID("0.125", 6, "44.1", 44100)
WHOLE_GRID("0.125", 6, "48", 48000)
WHOLE_GRID("0.125", 6, "96", 96000)
WHOLE_GRID("0.25", 12, "44.1", 44100)
WHOLE_GRID("0.25", 12, "48", 48000)
WHOLE_GRID("0.25", 12, "96", 96000)
WHOLE_GRID("1", 48, "44.1", 44100)
WHOLE_GRID("1", 48, "48", 48000)
WHOLE_GRID("1", 48, "96", 96000)
WHOLE_GRID("4", 192, "44.1", 44100)
WHOLE_GRID("4", 192, "48", 48000)
WHOLE_GRID("4", 192, "96", 96000)

namespace {

/// The longest a stream may take to start: a ring filled to a packet and its
/// margin, 50 ms or four periods of being looked at, and a few periods more for
/// what these are rounded up to and for a ring that held less than it should.
double longestStart(const Conditions& with) {
    const auto limits = PlaybackStream::limitsFor(with.rate, with.packet, with.card());
    const double period = static_cast<double>(with.period) / with.cardRate;
    return std::max(0.050, 4.0 * period) + 5.0 * period +
           static_cast<double>(limits.left + 2 * with.packet) / with.rate;
}

}  // namespace

TEST_CASE("Every stream that is not refused starts within a bounded time, and goes on" * kLong) {
    int refused = 0;
    for (const unsigned rate : kStreamRates) {
        for (const unsigned cardRate : kCardRates) {
            for (const size_t of48 : {6, 12, 16, 48, 192}) {
                for (const size_t period : {64, 256, 960, 2048, 4096}) {
                    for (const Lateness& late : {Lateness{0.0, 0.0}, Lateness{0.0005, 0.0005}}) {
                        Conditions with{packetAt(of48, rate), period, 0.0, 0.0, 0.0, late.card,
                                        late.network, 1.3, rate, cardRate};
                        CAPTURE(rate);
                        CAPTURE(cardRate);
                        CAPTURE(with.packet);
                        CAPTURE(period);
                        CAPTURE(late.card);
                        // What a refusal says would do has to start as well.
                        const auto why = PlaybackStream::whyNot(rate, with.packet, with.card());
                        if (why) {
                            ++refused;
                            const std::string before = "\"period\" of ";
                            const auto at = why->find(before);
                            REQUIRE(at != std::string::npos);
                            with.period = std::stoul(why->substr(at + before.size()));
                            REQUIRE_FALSE(PlaybackStream::whyNot(rate, with.packet, with.card()));
                        }
                        const Outcome out = played(with);
                        CHECK(out.startedAt >= 0.0);
                        CHECK(out.startedAt < longestStart(with));
                        CHECK(out.interruptions == 0);
                    }
                }
            }
        }
    }
    // 192 kHz on a card at 44.1 or 48 and its longest period, as the README says.
    CHECK(refused == 2 * 5 * 2);
}

TEST_CASE("Threads two milliseconds late do not keep a stream from starting") {
    for (const size_t packet : kPackets) {
        for (const size_t period : {64, 128, 256, 512, 1024}) {
            CAPTURE(packet);
            CAPTURE(period);
            const Conditions with{packet, period, 0.0, 0.0, 0.0, 0.002, 0.002, 1.0};
            const Outcome out = played(with);
            CHECK(out.startedAt >= 0.0);
            CHECK(out.startedAt < longestStart(with));
            CHECK(out.interruptions == 0);
            const Outcome in = captured(with);
            CHECK(in.startedAt >= 0.0);
            CHECK(in.startedAt < longestStart(with));
            CHECK(in.interruptions == 0);
        }
    }
}

TEST_CASE("Packets that always come in bursts are played too") {
    for (const size_t period : {64, 256}) {
        for (const double ms : {5.0, 8.0, 10.0, 12.0, 20.0, 40.0}) {
            Conditions with{48, period, 0.0, 0.0, 0.0, 0.0, 0.0, 5.0};
            with.burst = ms * 1e-3;
            CAPTURE(period);
            CAPTURE(ms);
            const double at = played(with).startedAt;
            CHECK(at >= 0.0);
            // Measured anew for every burst it is taken for, and no oftener.
            CHECK(at < static_cast<double>(StartGate::kMostBursts + 2) * longestStart(with));
        }
    }
}

TEST_CASE("The start, look by look") {
    // Periods of 256 and 240 left after a read; ten looks are 50 ms.
    const CardFormat card = cardOf(48000, 1, 256);
    StartGate gate(card, 256, 240);
    REQUIRE(gate.looks() == 10);
    const auto look = [&gate](double above, size_t leaveOut, bool start) {
        const StartGate::Step step = gate.next(above);
        CHECK(step.leaveOut == leaveOut);
        CHECK(step.start == start);
    };
    const auto measure = [&](double above) {
        look(-256.0, 0, false);
        for (int i = 0; i < 9; ++i) look(above, 256, false);
    };

    SUBCASE("Nothing starts before a period has come in") {
        for (int i = 0; i < 1000; ++i) look(-300.0, 0, false);
    }
    SUBCASE("What is too much on average is left out, once") {
        measure(30.0);
        look(30.0, 30, true);
    }
    SUBCASE("What is short of the target by less than a period is left in") {
        measure(-100.0);
        look(-100.0, 156, false);
        look(0.0, 0, true);
    }
    SUBCASE("And by more than a period, in two of them") {
        measure(-300.0);
        look(-300.0, 0, false);
        look(-44.0, 212, false);
        look(0.0, 0, true);
    }
    SUBCASE("A burst is left out and measured after, but not for ever") {
        look(-256.0, 0, false);
        for (size_t i = 0; i < StartGate::kMostBursts; ++i) look(1000.0, 1256, false);
        for (int i = 0; i < 9; ++i) look(1000.0, 256, false);
        look(1000.0, 1000, true);
    }
    SUBCASE("When the sender stops it waits for the next one") {
        measure(-496.0);
        look(-496.0, 0, false);
        look(-496.0, 16, false);
        for (int i = 0; i < 10; ++i) look(-496.0, 256, false);
        look(-496.0, 0, false);
        measure(0.0);
        look(0.0, 0, true);
    }
}

TEST_CASE("THD+N with the loop at work, by packet, drift and how late the thread wakes" * kLong) {
    // The worst tenth of a second of the eleventh and twelfth minute, as in the
    // README. Two, because at 3 ppm the level steps every 111 seconds only.
    struct Case {
        size_t packet;
        double ppm;
        double late;
        double most;  ///< dB
    };
    for (const Case& one : {Case{48, 100.0, 0.0, -150.0}, Case{48, 100.0, 0.0005, -149.0},
                            Case{48, 3.0, 0.0, -131.0}, Case{192, 100.0, 0.0, -142.0}}) {
        const Outcome heard =
            played({one.packet, 256, one.ppm, one.ppm, 0.0, one.late, 0.0, 720.0});
        const SineFit fit = worstTenth(heard.signal, 1000.0 * (1.0 + one.ppm * 1e-6), kRate);
        MESSAGE("packets of " << one.packet << ", " << one.ppm << " ppm, up to "
                              << 1000.0 * one.late << " ms late: THD+N " << fit.residual << " dB");
        CHECK(heard.interruptions == 0);
        CHECK(fit.residual < one.most);
    }
}

TEST_CASE("A period that is nearly a number of packets does not keep the loop quick" * kLong) {
    // The level is a sawtooth of nearly a packet then, seconds long, which is
    // not the drift of a clock: with only what the two have exactly in common,
    // 0.2 frames, it was -62 dB for the first of these and -86 for the second.
    struct Case {
        unsigned rate;
        size_t packet;
        unsigned cardRate;
        size_t period;
        double most;  ///< dB
    };
    for (const Case& one :
         {Case{88200, 353, 48000, 192, -147.0}, Case{48000, 192, 44100, 176, -150.0}}) {
        const Outcome heard = played({one.packet, one.period, 20.0, 20.0, 0.0, 0.0, 0.0, 720.0,
                                      one.rate, one.cardRate});
        const SineFit fit = worstTenth(heard.signal, 1000.0 * (1.0 + 20e-6), one.cardRate);
        MESSAGE(one.rate << " Hz in packets of " << one.packet << " on " << one.cardRate
                         << " Hz, periods of " << one.period << ": THD+N " << fit.residual
                         << " dB");
        CHECK(heard.interruptions == 0);
        CHECK(fit.residual < one.most);
    }
}

TEST_CASE("Channels that a dry ring left a packet apart are together again before audio goes in") {
    auto rings = makeRings();
    Transmitter transmitter{*rings, 0, 2, 48};
    CaptureStream stream(*rings, {0, 1}, {0, 1}, 48000, 48);
    stream.prepare(cardOf(48000, 2, 256));
    std::vector<float> interleaved(512);
    size_t position = 0;
    double now = 0.0;
    const auto run = [&](int periods) {
        for (int period = 0; period < periods; ++period) {
            now += 256 / kRate;
            transmitter.until(now);
            for (size_t i = 0; i < 256; ++i, ++position) {
                interleaved[2 * i] = sineAt(1000.0, kRate, static_cast<double>(position));
                interleaved[2 * i + 1] = interleaved[2 * i];
            }
            stream.take(interleaved.data(), 256);
        }
    };
    run(400);
    REQUIRE(sounds(lastSecond(transmitter.heard[0], 256)));

    // The card is late by 50 ms, and what goes in next falls between the
    // transmitter's reads of the first ring and of the second.
    now += 0.050;
    transmitter.until(now);
    std::vector<float> packet(48);
    (*rings)[0].read(packet.data(), 48);
    stream.take(interleaved.data(), 256);
    (*rings)[1].read(packet.data(), 48);
    REQUIRE((*rings)[0].available() != (*rings)[1].available());

    run(400);
    CHECK(stream.meter().restarts.load() == 1);
    CHECK((*rings)[0].available() == (*rings)[1].available());
    const auto left = lastSecond(transmitter.heard[0]);
    const auto right = lastSecond(transmitter.heard[1]);
    for (size_t i = 0; i < left.size(); ++i) REQUIRE(right[i] == left[i]);
    CHECK(worstTenth(left, 1000.0, kRate).level > 0.49);
}

TEST_CASE("The ring covers for a card thread as late as the card's own buffer allows") {
    // Always three periods at once out of a buffer of four, and every now and
    // then `late` frames later still. More than 1024 waiting is what the card
    // itself could not have held.
    const auto dryWhenLate = [](size_t late) {
        auto rings = makeRings();
        Transmitter transmitter{*rings, 0, 1, 48};
        CaptureStream stream(*rings, {0}, {0}, 48000, 48);
        CardFormat card = cardOf(48000, 1, 256);
        card.buffer = 1024;
        stream.prepare(card);
        std::vector<float> in(256);
        size_t taken = 0;
        int dryAtStart = 0;
        for (int round = 0; round < 4000; ++round) {
            const size_t behind = round > 2000 && round % 20 == 0 ? late : 0;
            const size_t held = (static_cast<size_t>(round) + 1) * 768 + behind;
            transmitter.until(static_cast<double>(held) / kRate);
            while (held - taken >= 256) {
                stream.take(in.data(), held - taken);
                taken += 256;
            }
            if (round == 2000) dryAtStart = transmitter.dry;
        }
        return transmitter.dry - dryAtStart;
    };
    CHECK(dryWhenLate(0) == 0);
    CHECK(dryWhenLate(200) == 0);
    CHECK(dryWhenLate(600) > 0);
}

TEST_CASE("Between two rates on the way out as well") {
    auto rings = makeRings();
    Transmitter transmitter{*rings, 0, 1, 48};
    CaptureStream stream(*rings, {0}, {0}, 48000, 48);
    stream.prepare(cardOf(44100, 1, 256));
    std::vector<float> in(256);
    for (int period = 1; period <= 60 * 44100 / 256; ++period) {
        transmitter.until(period * 256 / 44100.0);
        for (size_t i = 0; i < 256; ++i) {
            in[i] = sineAt(1000.0, 44100.0, (period - 1) * 256.0 + static_cast<double>(i));
        }
        stream.take(in.data(), 256);
    }
    const SineFit fit = worstTenth(lastSecond(transmitter.heard[0]), 1000.0, kRate);
    MESSAGE("THD+N " << fit.residual << " dB after a minute");
    CHECK(std::abs(fit.level - 0.5) < 0.001);
    CHECK(fit.residual < -147.0);
}
