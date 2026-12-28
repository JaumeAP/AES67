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
// A machine that stands still for longer than the buffers last interrupts any
// audio, and one that also builds something, or a virtual one, does so. So how
// late every processor runs a thread is recorded meanwhile, and only what is
// away from such a stall is judged: there nothing may be wrong. When that is
// too little of it the test fails as "not judged", which says nothing about the
// program. The figures are worked out after everything has been recorded, as
// that alone keeps a machine busy enough.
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
#include <pthread.h>
#include <sched.h>
#include <sys/resource.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>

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

/// What happened when, from several threads.
class Diary {
public:
    struct Entry {
        double at;
        std::string what;
        double seconds;  ///< it lasted, up to then
    };
    void add(const std::string& what, double seconds = 0.0) {
        const std::lock_guard<std::mutex> lock(mutex_);
        entries_.push_back({secondsNow(), what, seconds});
    }
    std::vector<Entry> all() const {
        const std::lock_guard<std::mutex> lock(mutex_);
        return entries_;
    }

private:
    mutable std::mutex mutex_;
    std::vector<Entry> entries_;
};

/// How late each processor runs a thread that wants to run every millisecond,
/// with more priority than anything here has.
class StallRecorder {
public:
    /// The ring has 4 ms for a thread that is late.
    static constexpr double kLeast = 0.002;

    StallRecorder() {
        const unsigned processors = std::thread::hardware_concurrency();
        for (unsigned i = 0; i < processors; ++i) threads_.emplace_back([this, i] { run(i); });
    }
    ~StallRecorder() {
        running_ = false;
        for (std::thread& thread : threads_) thread.join();
    }

    /// Whether some processor stood still at any time between these two.
    bool between(double from, double to) const {
        for (const Diary::Entry& stall : stalls_.all()) {
            if (stall.at >= from && stall.at - stall.seconds <= to) return true;
        }
        return false;
    }
    std::vector<Diary::Entry> all() const { return stalls_.all(); }
    /// Without the right to priority it measures its own lateness only.
    bool trusted() const { return trusted_; }

private:
    void run(unsigned processor) {
        cpu_set_t only;
        CPU_ZERO(&only);
        CPU_SET(processor, &only);
        pthread_setaffinity_np(pthread_self(), sizeof only, &only);
        sched_param priority{};
        priority.sched_priority = 90;
        if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &priority) != 0) trusted_ = false;
        while (running_) {
            const double before = secondsNow();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            const double late = secondsNow() - before - 0.001;
            if (late > kLeast) stalls_.add("stall", late);
        }
    }

    Diary stalls_;
    std::atomic<bool> running_{true};
    std::atomic<bool> trusted_{true};
    std::vector<std::thread> threads_;
};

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
    Diary xruns;

private:
    void run() {
        std::vector<float> block(kPeriod * 2);
        double frame = 0.0;
        while (running_) {
            const CardWait ready = pcm_->wait(100);
            if (ready == CardWait::Restarted) xruns.add("the test's player");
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
    explicit Recorder(size_t frames)
        : left_(frames), right_(frames), readAt_(frames / kPeriod + 1) {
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

    /// When this frame came out of the cable. After the recording.
    double timeOf(size_t frame) const {
        return readAt_.at(std::min(frame, frames() - 1) / kPeriod);
    }

    std::atomic<double> clickAt{0.0};
    Diary xruns;

private:
    static std::vector<float> part(const std::vector<float>& all, size_t from, size_t to) {
        return {all.begin() + static_cast<std::ptrdiff_t>(from),
                all.begin() + static_cast<std::ptrdiff_t>(to)};
    }

    void run() {
        std::vector<float> block(kPeriod * 2);
        while (running_) {
            const CardWait ready = pcm_->wait(100);
            if (ready == CardWait::Restarted) xruns.add("the test's recorder");
            if (ready != CardWait::Ready) continue;
            const double firstAt = secondsNow() - static_cast<double>(pcm_->waiting()) / kRate;
            if (!pcm_->read(block.data())) continue;
            const size_t at = frames_.load();
            readAt_[at / kPeriod] = firstAt;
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
    std::vector<double> readAt_;  ///< of each period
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
    /// What was interrupted, by the figures the status page has, and when.
    Diary interruptions;

    void tick() {
        service->tick(Service::Clock::now());
        const ServiceStatus status = service->status();
        const std::map<std::string, uint64_t> now{
            {"receiver", status.receivers.at(0).interruptions},
            {"sender", status.senders.at(0).interruptions},
            {"lost packets", status.receivers.at(0).lost},
            {"card played on", status.playback->xruns},
            {"card captured from", status.capture->xruns}};
        for (const auto& [what, count] : now) {
            if (count != counted_[what]) interruptions.add(what);
        }
        counted_ = now;
        for (const auto& line : log.changes(service->status())) std::cout << line << std::endl;
    }
    StreamStatus receiver() const { return service->status().receivers.at(0); }
    StreamStatus sender() const { return service->status().senders.at(0); }

private:
    std::map<std::string, uint64_t> counted_;
};

/// How long after a stall the audio may still show it, and what is noticed of
/// it by a test that looks every few milliseconds: a stream starts again within
/// 0.1 s with this period, and what is heard comes out of the cable another 0.1
/// later. And how far before: what is recorded late was played earlier.
constexpr double kAfterStall = 0.5;
constexpr double kBeforeStall = 0.1;

/// Whether something at that moment is the machine's doing.
bool excused(const StallRecorder& stalls, double at) {
    return stalls.between(at - kAfterStall, at + kBeforeStall);
}

/// Nothing may have been interrupted between these two but by a stall.
void checkInterruptions(const Diary& diary, const StallRecorder& stalls, double from, double to) {
    int caused = 0;
    for (const Diary::Entry& one : diary.all()) {
        if (one.at < from || one.at > to) continue;
        if (excused(stalls, one.at)) {
            ++caused;
            continue;
        }
        FAIL_CHECK("interrupted without a stall: " << one.what << ", " << one.at - from
                                                   << " s after the nominal part began");
    }
    if (caused > 0) std::cout << "interrupted by stalls: " << caused << std::endl;
}

/// What a tenth of a second with nothing missing stays below. A single sample
/// left out turns the 1 kHz tone by 0.13 rad in the middle of it, which is some
/// 30 dB below the tone, and a packet much more. What stays above -100 dB with
/// nothing missing is the pitch gliding while the loops make good for a drift
/// that jumped, or for a machine that stood still: a gliding tone is a little
/// off any sine.
constexpr double kWhole = -45.0;

/// A stream that started again turns its loop quick, which then follows what a
/// machine that stands still does to the level. The drift it has found is judged
/// when that is at least this long ago.
constexpr double kDriftSettles = 60.0;

/// How much of a part has to be away from stalls for the part to be judged.
constexpr double kLeastJudged = 0.5;

/// The two tones in a part of the recording: whole, in every tenth of a second
/// that no stall can have touched.
void checkTones(const Recorder& recorder, const StallRecorder& stalls, size_t from, size_t to,
                const std::string& when) {
    constexpr size_t kWindow = 4800;
    std::vector<double> residuals;
    size_t windows = 0;
    size_t broken = 0;
    double mostOff = 0.0;
    for (size_t at = from; at + kWindow <= to; at += kWindow) {
        ++windows;
        if (excused(stalls, recorder.timeOf(at)) ||
            excused(stalls, recorder.timeOf(at + kWindow))) {
            continue;
        }
        const SineFit left = fitSine(recorder.left(at, at + kWindow), kLeftTone, kRate);
        const SineFit right = fitSine(recorder.right(at, at + kWindow), kRightTone, kRate);
        residuals.push_back(std::max(left.residual, right.residual));
        mostOff = std::max(mostOff, std::abs(left.frequency / kLeftTone - 1.0) * 1e6);
        if (left.residual < kWhole && right.residual < kWhole &&
            std::abs(left.level - 0.5) < 0.001 && std::abs(right.level - 0.5) < 0.001) {
            continue;
        }
        ++broken;
        std::cout << when << ": not whole at " << recorder.timeOf(at) - recorder.timeOf(from)
                  << " s: THD+N " << left.residual << " and " << right.residual << " dB, level "
                  << left.level << " and " << right.level << std::endl;
    }
    const double judged = static_cast<double>(residuals.size()) / static_cast<double>(windows);
    std::cout << when << ": " << 100.0 * judged << " % of " << windows
              << " tenths of a second away from stalls";
    if (!residuals.empty()) {
        std::sort(residuals.begin(), residuals.end());
        std::cout << ", THD+N of these below " << residuals[residuals.size() / 2]
                  << " dB half of the time and " << residuals.back()
                  << " always, pitch within " << mostOff << " ppm";
    }
    std::cout << std::endl;
    CHECK(broken == 0);
    CHECK_MESSAGE(judged >= kLeastJudged,
                  when << ": not judged, the machine stood still too often");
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
    const StallRecorder stalls;
    Player player;
    Rig rig(kLargeBuffer);
    rig.waitForCards();
    Recorder recorder(static_cast<size_t>((seconds + 2 * shifted + 60.0) * kRate));
    rig.waitForAudio();
    player.playTones();
    rig.run(30.0);  // the loops are quick and still move the pitch at first

    struct Part {
        std::string name;
        size_t from;
        size_t to;
        double sender;    ///< the drift found, in ppm
        double receiver;
        double expected;  ///< of the sender; the receiver's is the opposite
        double ended;
    };
    std::vector<Part> parts;
    const auto record = [&](const std::string& name, double length, double expected) {
        const size_t from = recorder.frames();
        rig.run(length);
        parts.push_back({name, from, recorder.frames(), rig.sender().driftPpm,
                         rig.receiver().driftPpm, expected, secondsNow()});
    };
    const double cpu = processSeconds();
    const double began = secondsNow();
    record("nominal", seconds, 0.0);
    std::cout << "CPU: " << 100.0 * (processSeconds() - cpu) / (secondsNow() - began)
              << " % of one core, the test's own threads included" << std::endl;
    // The card the service captures from 100 ppm one way, the one it plays on
    // the other; then the other way round. A value above 100000 makes the
    // cable's card slower, so the network is the faster one for the sender.
    for (const long shift : {10L, -10L}) {
        REQUIRE(shiftRate(0, 100000 + shift));
        REQUIRE(shiftRate(1, 100000 - shift));
        record(shift > 0 ? "shifted one way" : "shifted the other way", shifted,
               10.0 * static_cast<double>(shift));
    }
    shiftRate(0, 100000);
    shiftRate(1, 100000);
    const double ended = secondsNow();

    double longest = 0.0;
    for (const auto& stall : stalls.all()) longest = std::max(longest, stall.seconds);
    std::cout << stalls.all().size() << " times a processor stood still for 2 ms or more, "
              << 1000.0 * longest << " ms at the most" << std::endl;
    if (!stalls.trusted()) MESSAGE("no right to priority: a stall may be this test's own");
    for (const Part& part : parts) {
        std::cout << part.name << ": drift found by the sender " << part.sender
                  << " ppm, by the receiver " << part.receiver << std::endl;
        checkTones(recorder, stalls, part.from, part.to, part.name);
        if (part.expected == 0.0 || shifted < 180.0) continue;
        const auto interruptions = rig.interruptions.all();
        const bool settled =
            std::none_of(interruptions.begin(), interruptions.end(), [&](const auto& one) {
                return one.at > part.ended - kDriftSettles && one.at < part.ended;
            });
        CHECK_MESSAGE(settled, part.name << ": the drift is not judged, a stream was "
                                         << "interrupted in the last minute");
        if (!settled) continue;
        // Three times what is left in simulated time.
        CHECK(std::abs(part.sender - part.expected) < 30.0);
        CHECK(std::abs(part.receiver + part.expected) < 30.0);
    }
    checkInterruptions(rig.interruptions, stalls, began, ended);
    checkInterruptions(player.xruns, stalls, began, ended);
    checkInterruptions(recorder.xruns, stalls, began, ended);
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
