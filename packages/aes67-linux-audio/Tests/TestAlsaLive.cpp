//
// TestAlsaLive.cpp
// AES67 Linux audio
//
// A tone through everything there is, on the ALSA loopback card (snd-aloop):
//
//   this test plays -> hw:Loopback,0,0 = hw:Loopback,1,0 -> capture -> sender
//   -> multicast on lo -> receiver -> playback -> hw:Loopback,0,1 =
//   hw:Loopback,1,1 -> this test records
//
// It has to come out whole for two minutes, and then with the cards' clocks
// pulled 100 ppm off either way while it runs, which snd-aloop does with a
// control, "PCM Rate Shift 100000".
//
// Needs the module, the right to open the card, and `ip link set lo multicast
// on`. AES67_LIVE_SECONDS makes the first part longer or shorter; the figures
// it prints are the ones in the README.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "AlsaCard.h"
#include "Service.h"
#include "StatusReport.h"
#include "support/FakeParts.h"

#include <alsa/asoundlib.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>

using namespace AES67;
using namespace AES67::LinuxAudio;
using namespace AES67::LinuxAudio::Test;

namespace {

constexpr double kRate = 48000.0;
constexpr double kLeftTone = 1000.0;
constexpr double kRightTone = 1700.0;
constexpr size_t kPeriod = 256;

double secondsNow() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

/// 43 ms. A virtual machine is not run at all for 10 to 20 ms now and then,
/// all of its processors at once, and no thread's priority helps against that.
constexpr unsigned kLargeBuffer = 2048;

/// A buffer of 0 is the default one, three periods.
CardSettings card(const std::string& device, unsigned buffer = 0) {
    return {device, 48000, 2, SampleFormat::S32, kPeriod, buffer};
}

/// Plays the two tones, or silence with one click in it.
class Player {
public:
    Player() : pcm_(makeAlsaPlayback(card("hw:Loopback,0,0", kLargeBuffer))) {
        std::string error;
        REQUIRE_MESSAGE(pcm_->open(error), error);
        thread_ = std::thread([this] { run(); });
    }
    ~Player() {
        running_ = false;
        thread_.join();
    }

    void playTones() { tones_ = true; }

    /// When the click goes into the cable, 0 until it is on its way.
    std::atomic<double> clickAt{0.0};
    std::atomic<bool> click{false};
    std::atomic<int> xruns{0};

private:
    void run() {
        std::vector<float> block(kPeriod * 2);
        double frame = 0.0;
        while (running_) {
            const CardWait ready = pcm_->wait(100);
            if (ready == CardWait::Restarted) ++xruns;
            if (ready != CardWait::Ready) continue;
            for (size_t i = 0; i < kPeriod; ++i, frame += 1.0) {
                block[2 * i] = tones_ ? sineAt(kLeftTone, kRate, frame) : 0.0F;
                block[2 * i + 1] = tones_ ? sineAt(kRightTone, kRate, frame) : 0.0F;
            }
            if (click.exchange(false)) {
                block[0] = 0.9F;
                clickAt = secondsNow() + static_cast<double>(pcm_->waiting()) / kRate;
            }
            pcm_->write(block.data());
        }
        pcm_->close();
    }

    std::unique_ptr<PlaybackCard> pcm_;
    std::atomic<bool> tones_{false};
    std::atomic<bool> running_{true};
    std::thread thread_;
};

/// Records what the service plays.
class Recorder {
public:
    explicit Recorder(size_t frames) : left_(frames), right_(frames) {
        pcm_ = makeAlsaCapture(card("hw:Loopback,1,1", kLargeBuffer));
        std::string error;
        REQUIRE_MESSAGE(pcm_->open(error), error);
        thread_ = std::thread([this] { run(); });
    }
    ~Recorder() {
        running_ = false;
        thread_.join();
    }

    size_t frames() const { return frames_.load(); }
    std::vector<float> left(size_t from, size_t to) const { return part(left_, from, to); }
    std::vector<float> right(size_t from, size_t to) const { return part(right_, from, to); }

    std::atomic<double> clickAt{0.0};
    std::atomic<int> xruns{0};

private:
    static std::vector<float> part(const std::vector<float>& all, size_t from, size_t to) {
        return {all.begin() + static_cast<std::ptrdiff_t>(from),
                all.begin() + static_cast<std::ptrdiff_t>(to)};
    }

    void run() {
        std::vector<float> block(kPeriod * 2);
        while (running_) {
            const CardWait ready = pcm_->wait(100);
            if (ready == CardWait::Restarted) ++xruns;
            if (ready != CardWait::Ready) continue;
            const double firstAt = secondsNow() - static_cast<double>(pcm_->waiting()) / kRate;
            if (!pcm_->read(block.data())) continue;
            const size_t at = frames_.load();
            for (size_t i = 0; i < kPeriod && at + i < left_.size(); ++i) {
                left_[at + i] = block[2 * i];
                right_[at + i] = block[2 * i + 1];
                if (clickAt.load() == 0.0 && std::abs(block[2 * i]) > 0.4F) {
                    clickAt = firstAt + static_cast<double>(i) / kRate;
                }
            }
            frames_.store(std::min(at + kPeriod, left_.size()));
        }
        pcm_->close();
    }

    std::unique_ptr<CaptureCard> pcm_;
    std::vector<float> left_;
    std::vector<float> right_;
    std::atomic<size_t> frames_{0};
    std::atomic<bool> running_{true};
    std::thread thread_;
};

/// Sets the control on both ends of a cable. 100000 is the nominal rate.
bool shiftRate(unsigned cable, long value) {
    snd_ctl_t* control = nullptr;
    if (snd_ctl_open(&control, "hw:Loopback", 0) < 0) return false;
    snd_ctl_elem_value_t* element = nullptr;
    snd_ctl_elem_value_alloca(&element);
    bool any = false;
    for (const unsigned device : {0U, 1U}) {
        snd_ctl_elem_value_clear(element);
        snd_ctl_elem_value_set_interface(element, SND_CTL_ELEM_IFACE_PCM);
        snd_ctl_elem_value_set_name(element, "PCM Rate Shift 100000");
        snd_ctl_elem_value_set_device(element, device);
        snd_ctl_elem_value_set_subdevice(element, cable);
        snd_ctl_elem_value_set_integer(element, 0, value);
        any = snd_ctl_elem_write(control, element) >= 0 || any;
    }
    snd_ctl_close(control);
    return any;
}

double processSeconds() {
    rusage used{};
    ::getrusage(RUSAGE_SELF, &used);
    return static_cast<double>(used.ru_utime.tv_sec + used.ru_stime.tv_sec) +
           static_cast<double>(used.ru_utime.tv_usec + used.ru_stime.tv_usec) * 1e-6;
}

/// The service between the two cables, ticked by the test.
struct Rig {
    std::string path{"/tmp/aes67-live-test.sdp"};
    std::unique_ptr<Service> service;
    StatusLog log;

    explicit Rig(unsigned buffer) {
        SenderSettings sender;
        sender.name = "Live test";
        sender.address = "239.255.81.1";
        sender.port = 45300;
        sender.channels = {0, 1};
        std::ofstream(path) << SDPParser::generate(
            describeSender(sender, "127.0.0.1", 0, "00-1D-C1-FF-FE-12-34-56", 1));
        ReceiverSettings receiver;
        receiver.name = "Back";
        receiver.describedBy = DescribedBy::File;
        receiver.source = path;
        receiver.routes = {{0, 0}, {1, 1}};

        Settings settings;
        settings.interfaceName = "lo";
        settings.playback = card("hw:Loopback,0,1", buffer);
        settings.capture = card("hw:Loopback,1,0", buffer);
        settings.senders = {sender};
        settings.receivers = {receiver};
        service = std::make_unique<Service>(
            settings,
            ServiceParts{makeAlsaPlayback, makeAlsaCapture,
                         [](const Settings&) {
                             return std::make_unique<FakeClock>(ClockStatus{
                                 ClockState::Locked, "00-1D-C1-FF-FE-12-34-56", 0, ""});
                         },
                         [](const std::string&) { return NetworkPlace{"127.0.0.1", 1}; }});
    }
    ~Rig() { std::remove(path.c_str()); }

    void waitForCards() {
        REQUIRE(within(10.0, [this] { tick(); }, [this] {
            const ServiceStatus status = service->status();
            return status.playback->running && status.capture->running;
        }));
    }
    void waitForAudio() {
        REQUIRE(within(15.0, [this] { tick(); },
                       [this] { return receiver().state == "receiving"; }));
    }
    void run(double seconds) {
        within(seconds, [this] { tick(); }, [] { return false; });
    }
    void tick() {
        service->tick(Service::Clock::now());
        for (const auto& line : log.changes(service->status())) std::cout << line << std::endl;
    }
    StreamStatus receiver() const { return service->status().receivers.at(0); }
    StreamStatus sender() const { return service->status().senders.at(0); }
};

struct Interruptions {
    uint64_t receiver, sender, lost, played, captured;
    bool operator==(const Interruptions&) const = default;
};

Interruptions interruptionsOf(const Rig& rig) {
    const ServiceStatus status = rig.service->status();
    return {status.receivers.at(0).interruptions, status.senders.at(0).interruptions,
            status.receivers.at(0).lost, status.playback->xruns, status.capture->xruns};
}

/// What a tenth of a second with nothing missing stays below. A single sample
/// left out turns the 1 kHz tone by 0.13 rad in the middle of it, which is some
/// 30 dB below the tone, and a packet much more. What stays above -100 dB with
/// nothing missing is the pitch gliding while the loops make good for a drift
/// that jumped, or for a machine that stood still: a gliding tone is a little
/// off any sine.
constexpr double kWhole = -45.0;

/// The residual that half of the tenths of a second stay below.
double middleResidual(const std::vector<float>& signal, double frequency) {
    constexpr size_t kWindow = 4800;
    std::vector<double> all;
    for (size_t at = 0; at + kWindow <= signal.size(); at += kWindow) {
        const auto from = signal.begin() + static_cast<std::ptrdiff_t>(at);
        all.push_back(fitSine({from, from + kWindow}, frequency, kRate).residual);
    }
    std::sort(all.begin(), all.end());
    return all.at(all.size() / 2);
}

/// The two tones in a part of the recording: whole, in every tenth of a second.
void checkTones(const Recorder& recorder, size_t from, size_t to, const char* when) {
    const SineFit left = worstTenth(recorder.left(from, to), kLeftTone, kRate);
    const SineFit right = worstTenth(recorder.right(from, to), kRightTone, kRate);
    std::cout << when << ": half of the time THD+N at 1 kHz is below "
              << middleResidual(recorder.left(from, to), kLeftTone) << " dB" << std::endl;
    std::cout << when << ": " << static_cast<double>(to - from) / kRate
              << " s, worst tenth of a second: THD+N " << left.residual << " dB at 1 kHz, "
              << right.residual << " dB at 1.7 kHz, level " << 20.0 * std::log10(left.level / 0.5)
              << " dB, frequency " << (left.frequency / kLeftTone - 1.0) * 1e6 << " ppm off"
              << std::endl;
    CHECK(left.residual < kWhole);
    CHECK(right.residual < kWhole);
    CHECK(std::abs(left.level - 0.5) < 0.001);
    CHECK(std::abs(right.level - 0.5) < 0.001);
}

}  // namespace

TEST_CASE("How long a click takes from the one card to the other") {
    for (const unsigned buffer : {0U, kLargeBuffer}) {
        REQUIRE(shiftRate(0, 100000));
        REQUIRE(shiftRate(1, 100000));
        Player player;
        Rig rig(buffer);
        rig.waitForCards();
        Recorder recorder(static_cast<size_t>(60.0 * kRate));
        rig.waitForAudio();
        rig.run(5.0);
        player.click = true;
        REQUIRE(within(3.0, [&] { rig.tick(); }, [&] { return recorder.clickAt.load() > 0.0; }));
        const double latency = recorder.clickAt.load() - player.clickAt.load();
        // What README.md adds up, with one packet of 48 frames each way: the
        // capture ring's two packets and the buffer less a period, the period
        // itself, the receiver's own packet, the playback ring's packet and
        // 4 ms, the card's buffer, and twice the filter's 64 frames.
        const double frames = buffer != 0 ? buffer : 3.0 * kPeriod;
        const double expected = (96 + frames + 48 + 48 + 192 + frames + 128) / kRate;
        std::cout << "buffers of " << frames << " frames: " << 1000.0 * latency
                  << " ms from card in to card out, " << 1000.0 * expected << " by arithmetic"
                  << std::endl;
        CHECK(std::abs(latency - expected) < 0.010);
    }
}

TEST_CASE("A tone in is the same tone out, for minutes and with the clocks pulled apart") {
    const char* asked = std::getenv("AES67_LIVE_SECONDS");
    const double seconds = asked != nullptr ? std::atof(asked) : 125.0;
    // Long enough to have found the most of a drift, because a step of 100 ppm
    // or more turns the loop quick: in simulated time it is within 6 ppm after
    // 180 s of a step of 100 ppm, and within 10 of one of 200. At the 0.006
    // rad/s it goes back to, it would have found 29 % by then.
    const double shifted = asked != nullptr ? seconds : 180.0;

    REQUIRE(shiftRate(0, 100000));
    REQUIRE(shiftRate(1, 100000));
    Player player;
    Rig rig(kLargeBuffer);
    rig.waitForCards();
    Recorder recorder(static_cast<size_t>((seconds + 2 * shifted + 60.0) * kRate));
    rig.waitForAudio();
    player.playTones();
    rig.run(30.0);  // the loops are quick and still move the pitch at first
    const Interruptions before = interruptionsOf(rig);
    const double cpu = processSeconds();
    const double began = secondsNow();
    size_t from = recorder.frames();
    rig.run(seconds);
    size_t to = recorder.frames();
    std::cout << "CPU: " << 100.0 * (processSeconds() - cpu) / (secondsNow() - began)
              << " % of one core, the test's own player and recorder included" << std::endl;
    checkTones(recorder, from, to, "nominal");
    CHECK(interruptionsOf(rig) == before);

    // The card the service captures from 100 ppm one way, the one it plays on
    // the other; then the other way round.
    for (const long shift : {10L, -10L}) {
        from = to;
        REQUIRE(shiftRate(0, 100000 + shift));
        REQUIRE(shiftRate(1, 100000 - shift));
        rig.run(shifted);
        to = recorder.frames();
        std::cout << "drift found: sender " << rig.sender().driftPpm << " ppm, receiver "
                  << rig.receiver().driftPpm << " ppm; ring " << rig.sender().fill << " and "
                  << rig.receiver().fill << " frames" << std::endl;
        checkTones(recorder, from, to, shift > 0 ? "shifted one way" : "shifted the other way");
        CHECK(interruptionsOf(rig) == before);
        if (shifted < 180.0) continue;
        // A value above 100000 makes the cable's card slower, so the network
        // is the faster one for the sender. 30 is three times what is left in
        // simulated time.
        const double ppm = 10.0 * static_cast<double>(shift);
        CHECK(std::abs(rig.sender().driftPpm - ppm) < 30.0);
        CHECK(std::abs(rig.receiver().driftPpm + ppm) < 30.0);
    }
    shiftRate(0, 100000);
    shiftRate(1, 100000);
    CHECK(player.xruns.load() == 0);
    CHECK(recorder.xruns.load() == 0);
}

TEST_CASE("A device that is not there, or does not do what is asked, says so") {
    std::string error;
    CHECK_FALSE(makeAlsaPlayback(card("hw:NoSuchCard"))->open(error));
    CHECK(error.find("hw:NoSuchCard") != std::string::npos);
    CardSettings wide = card("hw:Loopback,0,3");
    wide.channels = 100;
    CHECK_FALSE(makeAlsaPlayback(wide)->open(error));
    CHECK(error.find("100 channels") != std::string::npos);
}

TEST_CASE("Every format, both ways through the cable") {
    for (const SampleFormat format : {SampleFormat::S32, SampleFormat::S24In3,
                                      SampleFormat::S24In4, SampleFormat::S16,
                                      SampleFormat::Float}) {
        CardSettings out = card("hw:Loopback,0,2");
        CardSettings in = card("hw:Loopback,1,2");
        out.format = in.format = format;
        const auto player = makeAlsaPlayback(out);
        const auto recorder = makeAlsaCapture(in);
        std::string error;
        if (!player->open(error)) {
            MESSAGE(formatName(format) << " is not one of this module's: " << error);
            continue;
        }
        REQUIRE_MESSAGE(recorder->open(error), error);
        const std::vector<float> written(kPeriod * 2, 0.25F);
        std::vector<float> got(kPeriod * 2);
        bool same = false;
        for (int period = 0; period < 20 && !same; ++period) {
            REQUIRE(player->wait(1000) == CardWait::Ready);
            CHECK(player->waiting() <= player->format().buffer);
            REQUIRE(player->write(written.data()));
            if (recorder->wait(1000) == CardWait::Ready && recorder->read(got.data())) {
                same = got == written;
            }
        }
        CHECK_MESSAGE(same, formatName(format));
    }
}
