#ifndef SESSION_DIRECTORY_H
#define SESSION_DIRECTORY_H

//
// SessionDirectory
// AES67 macOS Driver
//
// One list of the sessions on the network, whichever way they were found.
//
// AES67 gear announces itself in ways that do not see each other: SAP shouts
// an SDP on 224.2.127.254 (SAPListener), RAVENNA registers `_rtsp._tcp` and
// serves its SDP to whoever asks with DESCRIBE (MDNSBrowser plus SDPFetcher),
// and NMOS publishes senders through IS-04. A device that does one of those
// and not the others is ordinary, not exotic -- and until this existed, only
// the SAP list reached the Manager app, so a Merging unit that registers a
// service and never announces was invisible in the interface of a driver that
// could already find it.
//
// What this class is: the place all of them arrive at, keyed by the session's
// own identity rather than by how it was heard, so the same session found
// twice is one entry that knows it was found twice. What it is not: a
// discoverer. It opens no socket and starts no thread; the discoverers call
// offer() and it decides what is new, what is a refresh and what has gone
// quiet.
//

#include "NetworkEngine/Discovery/SAPSessionTimeout.h"

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace AES67 {

/// How a session reached us. A session can arrive by more than one route,
/// which is why an entry carries a set of these rather than one value.
enum class DiscoverySource {
    SAP,    ///< announced on the SAP group
    RTSP,   ///< registered as _rtsp._tcp and described over RTSP
    NMOS,   ///< published as an IS-04 sender
};

const char* discoverySourceName(DiscoverySource source);

/// Whose session a description is, as its `o=` line says: its user name,
/// session id and address, and not its version, which changes with the
/// description (RFC 4566 SS 5.2). All empty when there is no usable line.
struct SessionOrigin {
    std::string user;
    std::string sessionId;
    std::string address;

    /// Which description of the session it is, and no part of whose it is: `==`
    /// leaves it out. 0 also when it is not a number.
    uint64_t version{0};

    bool isEmpty() const { return address.empty(); }

    /// An id of 0 identifies nothing: it is what a sender that never chose one
    /// writes for each session it has.
    bool hasSessionId() const { return sessionId.find_first_not_of('0') != std::string::npos; }

    bool operator==(const SessionOrigin& other) const {
        return user == other.user && sessionId == other.sessionId && address == other.address;
    }
};

/// One session, as the Manager app needs it: enough to show, and the SDP so
/// that subscribing to it needs nothing re-derived.
struct DiscoveredSessionEntry {
    std::string identity;            ///< dedupe key, see SessionDirectory::identityOf
    std::string sessionName;
    std::string sourceAddress;       ///< who told us (announcer or RTSP host)
    std::string multicastAddress;    ///< where the audio is
    int port{0};
    int ptpDomain{0};
    std::string sessionDescription;  ///< the full SDP

    /// Every route this session has been heard by, in the order first heard.
    std::vector<DiscoverySource> sources;

    std::chrono::steady_clock::time_point lastSeen{};

    /// Of an entry that is offered: this route said the same last time
    /// (SAPAnnouncement::isRepeat). It says nothing of a listed one.
    bool isRepeat{false};

    /// Of a listed entry: heard more than once.
    bool isRefreshed{false};

    bool heardBy(DiscoverySource source) const;
};

class SessionDirectory {
public:
    /// How long a session that nobody announces may go unrefreshed before it is
    /// dropped: one known over RTSP only, which is asked again every
    /// RTSPSessionDiscovery::kRefreshInterval for as long as its service is
    /// registered. One heard over SAP has the time of SAPSessionTimeout.
    static constexpr std::chrono::seconds kSessionTimeout{300};

    /// How long the host that announces a session has to be silent before
    /// another one that announces the same is taken for it, when the `o=` line
    /// names neither: three announcements at the usual 30 s. A sender that
    /// changed its address is followed after that, and a forged packet that
    /// got in is gone after that.
    static constexpr std::chrono::seconds kHostTimeout = kSapIntervalsMissed * kUsualSapInterval;

    /// Backstop against a flood of made-up sessions, well above what a plant
    /// has: a live one pushed out is missing until it is heard again. Which
    /// goes first is firstToGo()'s to say (FullSessionList.h).
    static constexpr size_t kMost = 1000;

    /// The identity of a session, which is what makes two sightings one
    /// entry.
    ///
    /// RFC 4566 SS 5.2: `o=<user> <sess-id> <sess-version> <nettype>
    /// <addrtype> <unicast-address>` names the session globally, and the
    /// version changes when the description does. So the key is the user,
    /// the session id and the origin address -- not the version, or an
    /// updated description would arrive as a second session. When there is no
    /// usable `o=` line, the destination the audio is on is the next best
    /// thing: two announcements for one address and port are one flow. With a
    /// session id of 0 it is the origin and the destination together: a host
    /// writes that id for all it sends, and several write "0 0" and 127.0.0.1.
    /// Such a session is another one when its destination changes, and the one
    /// it was stays listed for its time.
    static std::string identityOf(const std::string& sdp,
                                  const std::string& multicastAddress, int port);
    /// The same, of a description whose origin has been read already.
    static std::string identityOf(const SessionOrigin& origin,
                                  const std::string& multicastAddress, int port);

    static SessionOrigin originOf(const std::string& sdp);

    /// Records a sighting: a new session, or a refresh of one already here.
    ///
    /// A refresh keeps the identity and adds the source if it is new, takes
    /// the newer description (an announcer that changes its SDP is the case
    /// a=framecount arrived by), and moves lastSeen forward. One that is a
    /// repeat changes no description: another route may have said something
    /// newer since, and the two would take turns.
    ///
    /// An announcement from another host than the listed one, a repeat too, may
    /// do nothing, count as the listed host's, or take the whole entry: see the
    /// table of TestSessionDirectory.cpp. `now` is a parameter so the ageing
    /// can be tested without waiting an hour.
    void offer(const DiscoveredSessionEntry& entry,
               std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    /// What is on the network, sweeping what has gone quiet as it reads --
    /// the same shape as SAPListener::getDiscoveredStreams(). A session with
    /// no name of its own has its address and port in sessionName.
    std::vector<DiscoveredSessionEntry> sessions(
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;

    /// Forgets a session before its timeout, for a discoverer that knows it
    /// is gone: a SAP deletion, or a service withdrawn from mDNS. Returns
    /// whether anything was removed.
    ///
    /// `sourceAddress` is the host that says so. It has to be the listed one or
    /// the one that the `o=` line names, or anybody could remove any session.
    /// The entry goes whole, whatever else knew of it. A device that still
    /// serves the session over RTSP is asked again, and it is back.
    bool forget(const std::string& identity, const std::string& sourceAddress);

    size_t size() const;

private:
    /// With mutex_ held. const as sessions() is.
    void dropExpired(std::chrono::steady_clock::time_point now) const;

    mutable std::mutex mutex_;
    mutable std::vector<DiscoveredSessionEntry> entries_;
};

} // namespace AES67

#endif // SESSION_DIRECTORY_H
