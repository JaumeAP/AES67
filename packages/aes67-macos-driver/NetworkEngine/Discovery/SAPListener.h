#ifndef SAP_LISTENER_H
#define SAP_LISTENER_H

#include "NetworkEngine/Discovery/SessionDirectory.h"

#include <array>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>
#include <thread>
#include <atomic>
#include <functional>
#include <memory>

namespace AES67 {

struct SAPAnnouncement {
    std::string sessionDescription;  // The SDP content
    std::string sourceAddress;       // IP address of the announcer
    std::string sessionName;         // Name of the session
    std::string multicastAddress;    // Multicast address for the stream
    int port{0};                        // Port for the stream
    /// The PTP domain its a=ts-refclk states, and 0 when it states none: that
    /// is what SDPSession has then, and the domain AES67 starts from.
    int ptpDomain{0};

    /// When this session was last announced. A SAP announcer repeats
    /// itself indefinitely, so an entry that stops being refreshed means
    /// the sender is gone — see SAPListener::kSessionTimeout.
    std::chrono::steady_clock::time_point lastSeen;

    /// True for a SAP deletion packet (RFC 2974 type bit set) — the
    /// announcer saying this session is finished. Never appears in
    /// getDiscoveredStreams(); the listener acts on it by removing the
    /// matching session instead of waiting out kSessionTimeout.
    bool isDeletion{false};

    /// True in a callback for what the session's host said last, said again:
    /// the session is still there, and whoever acts on what is new has nothing
    /// to do. See SAPSessionList::take(). In getDiscoveredStreams(): heard more
    /// than once.
    bool isRepeat{false};

    /// SAP session identity, straight from the packet header and present in
    /// BOTH announcements and deletions (RFC 2974 §6): the 16-bit Message
    /// ID Hash (bytes 2-3) and the originating source (from byte 4).
    /// Together with sourceAddress, which nobody can copy out of a packet,
    /// this is the stable key the listener matches on, so a deletion — or a
    /// session with no SDP `s=` name — is still identified exactly, rather
    /// than by the optional, editable session name. A hash of 0 means the sender
    /// didn't supply a hash, in which case the listener falls back to
    /// (sessionName, sourceAddress), and for a session with no name to the
    /// user, session id and address of its `o=` line.
    ///
    /// The source is an IPv6 address in network order. That of an IPv4
    /// announcer (the header's A bit clear) is written the IPv4-mapped way,
    /// ::ffff:a.b.c.d (RFC 4291 §2.5.5.2), so that one field holds either.
    /// All zeros when the header was too short to have one.
    uint16_t msgIdHash{0};
    std::array<uint8_t, 16> originatingSource{};

    /// SessionDirectory::originOf() the description. Kept, because it is
    /// compared with that of every listed session.
    SessionOrigin origin;

    /// Of a listed session: its host has announced the same one since, with
    /// another description. See SAPSessionList::take().
    bool isOvertaken{false};

    /// Of a listed session with an id of 0 or with no `o=` line: its host has announced another one
    /// since at the same address and port, and SessionDirectory has one entry
    /// for both.
    bool isReplaced{false};

    SAPAnnouncement()  {}
};

using SAPAnnouncementCallback = std::function<void(const SAPAnnouncement&)>;

class SAPListener {
public:
    /// How long a session may go un-announced before it's dropped from
    /// getDiscoveredStreams().
    ///
    /// RFC 2974 announcers repeat on an interval derived from the
    /// announcement bandwidth, with 30 s the usual result in practice, and
    /// the AES67 Linux daemon (see
    /// Docs/comparison_ravenna_aes67_linux_driver.md) drops a remote
    /// source after ten missed announcements. 300 s is that same rule at
    /// the usual interval: tolerant of a few lost packets, but a list that
    /// still reflects what is actually on the network. A listener can't
    /// know the announcer's own interval, so this is a fixed timeout
    /// rather than a computed one.
    static constexpr std::chrono::seconds kSessionTimeout{300};

    SAPListener();
    ~SAPListener();
    
    /// Initialize the SAP listener.
    ///
    /// `interfaceIP` is the local address of the interface to join the SAP
    /// groups on -- the same one the audio is on. Empty means INADDR_ANY,
    /// which is what this always did and what leaves the choice to the
    /// kernel's routing table: on a machine whose audio network is a second
    /// interface, that listened on the wrong one, and on loopback it heard
    /// nothing at all while RTPSocket, which has always joined on the
    /// configured interface, heard everything.
    ///
    /// A socket it had already is closed first, as stop() does it.
    bool initialize(const std::string& interfaceIP = std::string());
    
    // Start listening for SAP announcements
    bool start();
    
    // Stop listening. What was heard stays listed for its time, and initialize()
    // and start() listen again, on a new socket.
    void stop();
    
    // Register a callback to receive SAP announcements, repeats included. It
    // runs on the listener's thread, between two packets.
    void registerAnnouncementCallback(const SAPAnnouncementCallback& callback);
    
    // Get the list of recently discovered streams
    std::vector<SAPAnnouncement> getDiscoveredStreams() const;

    /// Parse one SAP datagram (RFC 2974) into an announcement.
    ///
    /// Static and public so that the parsing can be exercised without a
    /// socket: everything this reads arrives unauthenticated from a
    /// multicast group anyone can send to, which makes it the part most
    /// worth pinning, and it had no test of its own until 2026-09-04.
    /// `sourceAddress` is the datagram's sender, which the parser only
    /// records — it does not come out of the packet's own bytes.
    ///
    /// An announcement that could not be read comes back with an empty
    /// sessionDescription, never as an exception: this runs inside
    /// coreaudiod.
    static SAPAnnouncement parseAnnouncement(const char* data, size_t length,
                                             const std::string& sourceAddress);

    /// Whether two packets are about the same session: the rule by which a
    /// repeat refreshes an entry and a deletion removes one.
    static bool sameSession(const SAPAnnouncement& a, const SAPAnnouncement& b);

private:
    class Impl;
    std::unique_ptr<Impl> pimpl_;
};

} // namespace AES67

#endif // SAP_LISTENER_H