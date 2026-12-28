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
#include <vector>

using namespace AES67::LinuxAudio;
using namespace AES67::LinuxAudio::Test;

namespace {

constexpr double kRate = 48000.0;

CardFormat cardOf(unsigned rate, unsigned channels, size_t period) {
    return {rate, channels, SampleFormat::S32, period, 3 * period};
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
    AES67::RTP::RingGuard guard{kRingFrames};
    Uneven late{0.0};  ///< of its packets, which keep their order
    double held{0.0};

    void until(double now) {
        std::vector<float> samples(packet);
        for (; next + held <= now; held = late.next()) {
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
            next += static_cast<double>(packet) / (kRate * (1.0 + ppm * 1e-6));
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

TEST_CASE("Ten minutes at 100 ppm: the sine comes out whole and nothing interrupts it") {
    for (const double ppm : {100.0, -100.0}) {
        auto rings = makeRings();
        const CardFormat card = cardOf(48000, 4, 256);
        Sender sender{*rings, {1, 3}, 48, kRate, ppm};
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

TEST_CASE("A stream whose packets do not fit under RingGuard is refused with the reason") {
    const CardFormat card = cardOf(48000, 2, 256);
    CHECK_FALSE(PlaybackStream::whyNot(48000, 48, card));
    CHECK_FALSE(PlaybackStream::whyNot(48000, 192, card));
    CHECK_FALSE(PlaybackStream::whyNot(96000, 96, card));
    const auto reason = PlaybackStream::whyNot(48000, 512, cardOf(48000, 2, 1024));
    REQUIRE(reason);
    CHECK(reason->find("512") != std::string::npos);
    CHECK(reason->find("1024") != std::string::npos);
    // 4 ms at 96 kHz: the period of 192 is a whole packet, so the level steps
    // by one when the clocks slip, and there is no room for that.
    const auto other = PlaybackStream::whyNot(96000, 384, cardOf(48000, 2, 192));
    REQUIRE(other);
    CHECK(other->find("\"period\" of 1024 would do") != std::string::npos);
    CHECK_FALSE(PlaybackStream::whyNot(96000, 384, cardOf(48000, 2, 1024)));
}

TEST_CASE("Every AES67 packet time goes with every usual period at 48 kHz") {
    for (const size_t packet : {6, 12, 16, 48, 192}) {
        for (const size_t period : {64, 128, 192, 240, 256, 480, 512, 960, 1024, 2048, 4096}) {
            CAPTURE(packet);
            CAPTURE(period);
            CHECK_FALSE(PlaybackStream::whyNot(48000, packet, cardOf(48000, 2, period)));
        }
    }
    // And short packets of 192 kHz with the default one, with less than 4 ms.
    CHECK_FALSE(PlaybackStream::whyNot(192000, 24, cardOf(48000, 2, 256)));
}

TEST_CASE("On a card that turned out not to go with the packets a stream is silent") {
    // 192 kHz in packets of 1 ms goes with a period of 128, and not with the
    // 256 a card may make of it: those are 1024 of the stream's frames.
    REQUIRE_FALSE(PlaybackStream::whyNot(192000, 192, cardOf(48000, 1, 128)));
    REQUIRE(PlaybackStream::whyNot(192000, 192, cardOf(48000, 1, 256)));
    auto rings = makeRings();
    PlaybackStream stream(*rings, {0}, 192000, 192);
    stream.prepare(cardOf(48000, 1, 256));
    (*rings)[0].write(std::vector<float>(8000, 0.5F).data(), 8000);
    std::vector<float> out(256);
    for (int period = 0; period < 20; ++period) {
        stream.render(out.data(), 512);
        REQUIRE(std::all_of(out.begin(), out.end(), [](float s) { return s == 0.0F; }));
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

TEST_CASE("What the card captures is sent whole, ten minutes at 100 ppm") {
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
};

struct Outcome {
    std::vector<float> signal{};  ///< of the last two minutes, when playing
    double startedAt{-1.0};       ///< when the first sound came
    int interruptions{0};         ///< by either side, since then
};

/// The frame a card is at each time its thread has woken for the next period.
class CardThread {
public:
    CardThread(size_t period, double late) : period_(period), late_(late * kRate) {}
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
    Sender sender{*rings, {0}, with.packet, kRate, with.ppm};
    sender.late = Uneven(with.networkLate);
    PlaybackStream stream(*rings, {0}, 48000, with.packet);
    const CardFormat card = cardOf(48000, 1, with.period);
    stream.prepare(card);
    CardThread thread(with.period, with.cardLate);
    std::vector<float> out(with.period);
    Outcome outcome;
    int atStart = 0;
    size_t written = card.buffer;
    for (size_t at = thread.wake(); static_cast<double>(at) < with.seconds * kRate;
         at = thread.wake()) {
        const double now = static_cast<double>(at) / kRate;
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
    transmitter.late = Uneven(with.networkLate);
    CaptureStream stream(*rings, {0}, {0}, 48000, with.packet);
    stream.prepare(cardOf(48000, 1, with.period));
    CardThread thread(with.period, with.cardLate);
    std::vector<float> in(with.period);
    Outcome outcome;
    int atStart = 0;
    size_t taken = 0;
    for (size_t at = thread.wake(); static_cast<double>(at) < with.seconds * kRate;
         at = thread.wake()) {
        const double now = static_cast<double>(at) / kRate;
        if (now >= with.stepAt) transmitter.ppm = with.ppmAfter;
        transmitter.until(now);
        if (outcome.startedAt < 0.0 && sounds(transmitter.heard[0])) {
            outcome.startedAt = now;
            atStart = transmitter.dry;
        }
        for (; taken + with.period <= at; taken += with.period) {
            for (size_t i = 0; i < with.period; ++i) {
                in[i] = sineAt(1000.0, kRate, static_cast<double>(taken + i));
            }
            stream.take(in.data(), at - taken);
        }
    }
    outcome.interruptions =
        transmitter.dry - atStart + static_cast<int>(stream.meter().restarts.load());
    return outcome;
}

/// The one it is hard for: playing, a ring runs dry when the network becomes
/// the slower one, and capturing when it becomes the faster one.
void checkStep(size_t packet, size_t period, double ppm, double cardLate, double networkLate) {
    CAPTURE(packet);
    CAPTURE(period);
    CAPTURE(ppm);
    CAPTURE(cardLate);
    CAPTURE(networkLate);
    REQUIRE_FALSE(PlaybackStream::whyNot(48000, packet, cardOf(48000, 1, period)));
    const Conditions with{packet, period, ppm, -ppm, 350.0, cardLate, networkLate, 420.0};
    const Outcome out = played(with);
    CHECK(out.startedAt >= 0.0);
    CHECK(out.interruptions == 0);
    const Conditions opposite{packet, period, -ppm, ppm, 350.0, cardLate, networkLate, 420.0};
    const Outcome in = captured(opposite);
    CHECK(in.startedAt >= 0.0);
    CHECK(in.interruptions == 0);
}

constexpr size_t kPackets[] = {6, 12, 48, 192};
constexpr size_t kPeriods[] = {64, 128, 256, 512, 1024};

void wholeGrid(size_t packet) {
    for (const size_t period : kPeriods) {
        for (const double ppm : {100.0, -100.0}) {
            for (const auto& [card, network] :
                 {std::pair{0.0, 0.0}, std::pair{0.0002, 0.0}, std::pair{0.002, 0.0005},
                  std::pair{0.0005, 0.001}}) {
                checkStep(packet, period, ppm, card, network);
            }
        }
    }
}

}  // namespace

TEST_CASE("A clock that steps 200 ppm interrupts nothing") {
    // The corners of the grid below: periods of 64 leave a ring the least to
    // spare, and long packets with long periods leave RingGuard the least room.
    checkStep(6, 64, 100.0, 0.002, 0.0005);
    checkStep(48, 64, 100.0, 0.002, 0.0005);
    checkStep(192, 64, 100.0, 0.0002, 0.0005);
    checkStep(192, 1024, -100.0, 0.002, 0.0005);
}

// All of it, two minutes for each: TestAudiodStreams -ns -tc="The whole grid*"
TEST_CASE("The whole grid with packets of 0.125 ms" * doctest::skip()) { wholeGrid(6); }
TEST_CASE("The whole grid with packets of 0.25 ms" * doctest::skip()) { wholeGrid(12); }
TEST_CASE("The whole grid with packets of 1 ms" * doctest::skip()) { wholeGrid(48); }
TEST_CASE("The whole grid with packets of 4 ms" * doctest::skip()) { wholeGrid(192); }

TEST_CASE("A stream starts within a bounded time, and goes on, however it is late") {
    for (const size_t packet : kPackets) {
        for (const size_t period : kPeriods) {
            // What is waited for: a ring filled to a packet and its margin, 50
            // ms and what the periods round them up to, and a period or two
            // more when the ring held less than it should on average.
            const double most =
                0.050 + static_cast<double>(2 * packet + 384 + 5 * period) / kRate;
            for (const auto& [card, network] :
                 {std::pair{0.0, 0.0}, std::pair{0.0002, 0.0}, std::pair{0.0, 0.0005},
                  std::pair{0.002, 0.002}}) {
                CAPTURE(packet);
                CAPTURE(period);
                CAPTURE(card);
                CAPTURE(network);
                const Conditions with{packet, period, 0.0, 0.0, 0.0, card, network, 1.0};
                const Outcome out = played(with);
                CHECK(out.startedAt >= 0.0);
                CHECK(out.startedAt < most);
                CHECK(out.interruptions == 0);
                const Outcome in = captured(with);
                CHECK(in.startedAt >= 0.0);
                CHECK(in.startedAt < most);
                CHECK(in.interruptions == 0);
            }
        }
    }
}

TEST_CASE("THD+N with the loop at work, by packet, drift and how late the thread wakes") {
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
