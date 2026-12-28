//
// TestSinkFollowRandom.cpp
// AES67 macOS Driver
//
// Receive streams among senders that do anything at any time: sessions that
// start, stop, change, end with and without a word, fall silent and come back,
// a network that goes away, a stranger who borrows names, and somebody who
// points a stream by hand. What is announced goes the way it does in the driver
// and in the Linux service, through SAPSessionList, SessionReader and
// SinkFollower, second by second of a clock of its own. The seed of each run is
// fixed.
//
// Whatever happens:
//
//   - a stream does not leave the address where packets arrive, unless its own
//     session, by an id that is not 0, says something else;
//   - it takes nothing that a stranger says;
//   - what was announced when somebody pointed it does not take it until that
//     says something else;
//   - it does not go back to a session it left, with nothing new of it;
//   - an outage of this host's network takes it from no session that goes on;
//   - and once nothing changes any more it is where there is audio of its name
//     within kSettled, if there is some.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/Discovery/SAPSessionList.h"
#include "NetworkEngine/Discovery/SessionReader.h"
#include "NetworkEngine/SinkFollow.h"
#include "support/SapPacket.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <optional>
#include <random>
#include <set>
#include <string>
#include <vector>

using namespace AES67;

namespace {

using std::chrono::seconds;

constexpr int kEvery = 30;     ///< seconds between two announcements of a session
constexpr int kSessions = 4;   ///< of one host
constexpr int kEventful = 900;

/// A round over all the others, each heard and waited for, after the last one
/// that was left may be tried again.
constexpr int kSettled = static_cast<int>(kSinkTriesAgainAfter.count()) +
                         kSessions * (static_cast<int>(kSinkWaitsForItsOwn.count()) + kEvery + 2);

struct Session {
    int id{0};
    int version{1};
    int group{0};
    uint8_t hash{0};
    int channels{2};
    std::string name{"Mix"};
    bool isAnnounced{false};
    std::optional<int> audioSince;
    int phase{0};  ///< of its announcements
};

const std::string kHost = "192.168.1.50";
const std::string kStranger = "192.168.1.66";
constexpr int kStrangersGroup = 250;

std::string addressOf(int group) { return "239.69.6." + std::to_string(group); }

std::string describe(const Session& session, const std::string& origin = kHost) {
    return "v=0\r\no=- " + std::to_string(session.id) + " " + std::to_string(session.version) +
           " IN IP4 " + origin + "\r\ns=" + session.name + "\r\nc=IN IP4 " +
           addressOf(session.group) + "/32\r\nt=0 0\r\nm=audio 5004 RTP/AVP 97\r\n" +
           "a=rtpmap:97 L24/48000/" + std::to_string(session.channels) + "\r\na=ptime:1\r\n";
}

/// What tells one description from another here: every change has a new group.
std::string keyOf(const SDPSession& session) {
    return std::to_string(session.sessionID) + "@" + session.connectionAddress;
}

class World {
public:
    World(uint32_t seed, bool haveIds, bool haveHashes)
        : random_(seed), haveIds_(haveIds), haveHashes_(haveHashes) {
        for (Session& session : sessions_) begin(session);
        sessions_[0].channels = 2;
        for (int which = 0; which < 2; ++which) start(sessions_[static_cast<size_t>(which)]);
        takes_ = *SDPParser::parseString(describe(sessions_[0]));
        listeningSince_ = second_;
    }

    void run() {
        for (int i = 0; i < kEventful; ++i) {
            if (chance(12)) happen();
            if (silenceUntil_ > 0 && silenceUntil_ == second_) bringBack();
            step();
        }
        // From here on nothing changes, and the network is there.
        if (silenceUntil_ > second_) bringBack();
        outageUntil_ = std::min(outageUntil_, second_);
        for (int i = 0; i < kSettled; ++i) step();
        if (isThereAudioToFind()) {
            CAPTURE(keyOf(takes_));
            CAPTURE(whatIsThere());
            CHECK(audio_.state == SinkAudio::State::Arriving);
            ++settled_;
        }
    }

    int moves() const { return moves_; }
    int settled() const { return settled_; }

private:
    bool chance(uint32_t percentPerTenth) { return random_() % 1000 < percentPerTenth; }
    int among(int count) { return static_cast<int>(random_() % static_cast<uint32_t>(count)); }
    Session& anyOf() { return sessions_[static_cast<size_t>(among(kSessions))]; }

    /// A session with everything new about it.
    void begin(Session& session) {
        session.id = haveIds_ ? ++lastId_ : 0;
        session.version = 1;
        change(session);
    }
    void change(Session& session) {
        session.group = ++lastGroup_;
        session.hash = haveHashes_ ? static_cast<uint8_t>(lastGroup_) : uint8_t{0};
        ++session.version;
        session.channels = among(8) == 0 ? 4 : 2;  // four are not for this stream
        // No two in one second: without an id and a hash the later of them would
        // be all that is ever listed.
        const int turn = kEvery / kSessions;
        session.phase = static_cast<int>(&session - sessions_.data()) * turn + among(turn);
    }
    void start(Session& session) {
        session.isAnnounced = true;
        session.audioSince = second_;
        say(session);
    }

    SAPAnnouncement packet(const Session& session, const std::string& text, bool isDeletion,
                           const std::string& from) {
        const std::string bytes = TestSupport::sapPacket(session.hash, text, isDeletion);
        SAPAnnouncement heard = SAPListener::parseAnnouncement(bytes.data(), bytes.size(), from);
        heard.lastSeen = now();
        return heard;
    }
    void say(const Session& session) {
        if (isUp()) list_.take(packet(session, describe(session), false, kHost));
    }
    void withdraw(const Session& session) {
        const std::string text = describe(session);
        const size_t line = text.find("o=");
        if (isUp()) {
            list_.withdraw(
                packet(session, text.substr(line, text.find("s=") - line), true, kHost));
        }
    }

    void happen() {
        Session& session = anyOf();
        switch (among(12)) {
            case 0:
            case 1:  // the audio stops or comes back, and nobody says so
                session.audioSince = session.audioSince ? std::nullopt : std::optional(second_);
                break;
            case 2:  // ends
                if (session.isAnnounced) withdraw(session);
                session.isAnnounced = false;
                session.audioSince.reset();
                break;
            case 3:  // stops without a word
                session.isAnnounced = false;
                session.audioSince.reset();
                break;
            case 4:
            case 5:  // starts, or restarts as another session
                begin(session);
                start(session);
                break;
            case 6:
            case 7:  // changes where it is sent
                if (!session.isAnnounced) break;
                change(session);
                if (session.audioSince) session.audioSince = second_;
                say(session);
                break;
            case 8:  // this host hears nothing
                outageUntil_ = second_ + 1 + among(150);
                break;
            case 9:  // the sender is away, and comes back with its audio later
                if (silenceUntil_ > second_) break;
                silenceUntil_ = second_ + 1 + among(60);
                away_ = sessions_;
                for (Session& each : sessions_) {
                    each.isAnnounced = false;
                    each.audioSince.reset();
                }
                break;
            case 10: {  // a stranger with a "Mix" of its own, and one that is not
                Session honest = session;
                honest.name = "Mix";
                honest.group = kStrangersGroup;
                honest.hash = 254;
                Session forged = honest;
                forged.id = static_cast<int>(takes_.sessionID);
                forged.hash = 255;
                if (!isUp()) break;
                list_.take(packet(honest, describe(honest, kStranger), false, kStranger));
                list_.take(packet(forged, describe(forged), false, kStranger));
                break;
            }
            case 11:
                pointByHand(session);
                break;
        }
    }

    void bringBack() {
        silenceUntil_ = 0;
        for (size_t which = 0; which < away_.size(); ++which) {
            if (sessions_[which].isAnnounced || !away_[which].isAnnounced) continue;
            sessions_[which] = away_[which];
            say(sessions_[which]);
            if (sessions_[which].audioSince) sessions_[which].audioSince = second_ + among(50);
        }
    }

    /// At a session, at a group with none, or at another group for the session
    /// it takes.
    void pointByHand(const Session& session) {
        SDPSession wanted = *SDPParser::parseString(describe(session));
        if (among(3) == 0) wanted.connectionAddress = addressOf(++lastGroup_);
        if (among(3) == 0) {
            wanted = takes_;
            wanted.connectionAddress = addressOf(++lastGroup_);
        }
        if (wanted.numChannels != takes_.numChannels) return;  // refused
        follower_ = SinkFollower::pointedByHand(takes_, wanted, reader_.sessions());
        setAside_.clear();
        const auto setAside = [&](const SDPSession& one) {
            if (keyOf(one) != keyOf(wanted) && one.sessionName == wanted.sessionName) {
                setAside_[keyOf(one)] = one;
            }
        };
        setAside(takes_);
        for (const AnnouncedSession& one : reader_.sessions()) setAside(one);
        // Of a session that is heard later in the version it was pointed with,
        // that is not news either.
        const SDPSession own = *SDPParser::parseString(describe(session));
        if (haveIds_ && sameOrigin(own, wanted)) setAside(own);
        left_.clear();
        listen(wanted);
    }

    void listen(const SDPSession& session) {
        takes_ = session;
        listeningSince_ = second_;
        lastPacket_.reset();
    }

    bool isUp() const { return second_ >= outageUntil_; }
    SinkAudio::TimePoint now() const { return at(second_); }
    static SinkAudio::TimePoint at(int second) { return SinkAudio::TimePoint{} + seconds(second); }

    /// Which session of the world is sent to that address, if there is one.
    const Session* sentTo(const std::string& address) const {
        for (const Session& session : sessions_) {
            if (addressOf(session.group) == address) return &session;
        }
        return nullptr;
    }
    bool hasAudio(const Session* session) const {
        return session != nullptr && session->audioSince && *session->audioSince <= second_;
    }

    void step() {
        ++second_;
        for (const Session& session : sessions_) {
            if (session.isAnnounced && (second_ + session.phase) % kEvery == 0) say(session);
        }
        // The group is joined again up to five seconds after an outage.
        if (second_ == outageUntil_) rejoined_ = second_ + among(6);
        if (isUp() && second_ >= rejoined_ && hasAudio(sentTo(takes_.connectionAddress))) {
            lastPacket_ = second_;
        }
        audio_ = SinkAudio::at(now(), at(listeningSince_),
                               lastPacket_ ? std::optional(at(*lastPacket_)) : std::nullopt);
        reader_.read(list_.current(now()));
        noteWhatIsNew();

        for (const SDPSession& next : follower_.next(takes_, reader_.sessions(), audio_, now())) {
            check(next);
            if (next.numChannels != takes_.numChannels) continue;  // refused
            ++moves_;
            const SDPSession before = takes_;
            if (before.sessionID == 0 || before.sessionID != next.sessionID) setAside_.clear();
            left_[keyOf(before)] = second_;
            listen(next);
            follower_.moved(before, next, now());
            break;
        }
    }

    /// Forgets what the stream may take again.
    void noteWhatIsNew() {
        if (audio_.state == SinkAudio::State::Arriving) left_.clear();
        if (!haveIds_) return;  // nothing tells a change from another session
        std::set<std::string> said;
        std::set<uint64_t> ids;
        for (const AnnouncedSession& one : reader_.sessions()) {
            if (one.originAddress != kHost) continue;
            said.insert(keyOf(one));
            ids.insert(one.sessionID);
        }
        for (auto one = left_.begin(); one != left_.end();) {
            one = said.count(one->first) == 0 ? left_.erase(one) : std::next(one);
        }
        for (auto one = setAside_.begin(); one != setAside_.end();) {
            const bool isChanged =
                said.count(one->first) == 0 && ids.count(one->second.sessionID) != 0;
            one = isChanged ? setAside_.erase(one) : std::next(one);
        }
    }

    bool isOwnAnnounced() const {
        return std::any_of(reader_.sessions().begin(), reader_.sessions().end(),
                           [&](const SDPSession& one) { return sameOrigin(one, takes_); });
    }

    void check(const SDPSession& next) {
        CAPTURE(second_);
        CAPTURE(keyOf(takes_));
        CAPTURE(keyOf(next));
        const bool isOwn = next.sessionID != 0 && next.sessionID == takes_.sessionID;
        if (!isOwn) CHECK(audio_.state != SinkAudio::State::Arriving);
        CHECK(next.originAddress == kHost);
        CHECK(next.connectionAddress != addressOf(kStrangersGroup));
        CHECK(next.sessionName == "Mix");
        CHECK(setAside_.count(keyOf(next)) == 0);

        const bool isOver = haveIds_ && !isOwnAnnounced();
        const auto left = left_.find(keyOf(next));
        if (left != left_.end() && !isOwn && !isOver) {
            CHECK(second_ - left->second >= kSinkTriesAgainAfter.count());
        }
        // Packets came from there and are still being sent.
        const Session* sender = sentTo(takes_.connectionAddress);
        if (!isOwn && !isOver && lastPacket_ && hasAudio(sender)) {
            CHECK(*sender->audioSince > *lastPacket_);
        }
    }

    std::string whatIsThere() const {
        std::string all;
        for (const Session& session : sessions_) {
            const std::string key = keyOf(*SDPParser::parseString(describe(session)));
            all += "\n" + key + (session.isAnnounced ? ", announced" : "") +
                   (session.audioSince ? ", audio" : "") +
                   (setAside_.count(key) != 0 ? ", set aside" : "") + ", " +
                   std::to_string(session.channels) + " channels";
        }
        for (const AnnouncedSession& one : reader_.sessions()) {
            all += "\nlisted: " + keyOf(one) + " of " + one.originAddress;
        }
        return all;
    }

    /// Of its name, that it can play and that nobody pointed it away from. That
    /// is known of what has been announced.
    bool isThereAudioToFind() const {
        return std::any_of(sessions_.begin(), sessions_.end(), [&](const Session& session) {
            const SDPSession said = *SDPParser::parseString(describe(session));
            return session.isAnnounced && session.audioSince && session.channels == 2 &&
                   setAside_.count(keyOf(said)) == 0;
        });
    }

    std::mt19937 random_;
    bool haveIds_;
    bool haveHashes_;
    int second_{1000};
    int lastId_{100};
    int lastGroup_{0};
    int outageUntil_{0};
    int rejoined_{0};
    int silenceUntil_{0};
    std::vector<Session> sessions_{static_cast<size_t>(kSessions)};
    std::vector<Session> away_;

    SAPSessionList list_;
    SessionReader reader_;
    SinkFollower follower_;
    SDPSession takes_;
    SinkAudio audio_;
    int listeningSince_{0};
    std::optional<int> lastPacket_;

    std::map<std::string, SDPSession> setAside_;
    std::map<std::string, int> left_;
    int moves_{0};
    int settled_{0};
};

} // namespace

TEST_CASE("Whatever Its Sender Does, A Sink Keeps Its Audio Or Finds It") {
    for (const bool haveIds : {true, false}) {
        for (const bool haveHashes : {true, false}) {
            CAPTURE(haveIds);
            CAPTURE(haveHashes);
            int moves = 0;
            int settled = 0;
            // As many as a build with a sanitizer runs in half a minute.
            for (uint32_t seed = 1; seed <= 50; ++seed) {
                CAPTURE(seed);
                World world(seed, haveIds, haveHashes);
                world.run();
                moves += world.moves();
                settled += world.settled();
            }
            // Or it would have shown nothing.
            CHECK(moves > 50);
            CHECK(settled > 20);
        }
    }
}
