#include "SAPListener.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <cstring>
#include <mutex>
#include <thread>
#include <iostream>
#include <vector>
#include <algorithm>
#include "Driver/SDPFields.h"
#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/SAPSessionList.h"
#include "NetworkEngine/Discovery/SessionDirectory.h"
#include "NetworkEngine/MulticastRejoiner.h"
#include "NetworkEngine/OwnMulticastOnly.h"

namespace AES67 {

// PIMPL idiom to hide platform-specific implementation details
class SAPListener::Impl {
public:
    static constexpr uint16_t kSapPort = 9875; // RFC 2974, shared by every SAP group

    Impl() : running_(false) {
    }
    
    ~Impl() {
        stop();
    }
    
    bool initialize(const std::string& interfaceIP) {
        stop();  // whatever socket it had

        // Create UDP socket
        sockFd_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (sockFd_ < 0) {
            std::cerr << "Failed to create SAP socket" << '\n';
            return false;
        }
        
        // SO_REUSEADDR and SO_REUSEPORT both, the way RTPSocket does it. The
        // SAP port is shared by everything on the machine that listens for
        // announcements -- this driver inside coreaudiod and the controller
        // application beside it, which runs the same discovery itself because
        // it must work where no driver is installed. On macOS REUSEADDR alone
        // is not enough for that: the second process to bind 9875 was refused
        // outright, and its session list stayed empty with nothing to say why.
        int opt = 1;
        if (setsockopt(sockFd_, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) < 0) {
            std::cerr << "Failed to set socket options" << '\n';
            closeSocket();
            return false;
        }
        if (setsockopt(sockFd_, SOL_SOCKET, SO_REUSEPORT, &opt, sizeof(opt)) < 0) {
            std::cerr << "SAP: SO_REUSEPORT refused — another listener on this machine "
                         "will not be able to share the port" << '\n';
        }

        // A 1 s receive timeout so the listen loop wakes periodically even on a
        // quiet network — needed so the multicast membership can be re-joined
        // after an interface flap (see MulticastRejoiner) rather than only when
        // a packet happens to arrive.
        struct timeval rcvto{1, 0};
        setsockopt(sockFd_, SOL_SOCKET, SO_RCVTIMEO, &rcvto, sizeof(rcvto));
        
        // Bind to INADDR_ANY on the SAP port rather than to one multicast
        // address, so the socket can receive traffic for MORE THAN ONE SAP
        // group — see the two joins below. Binding to a specific group
        // address would restrict us to that group alone.
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(kSapPort);
        addr.sin_addr.s_addr = htonl(INADDR_ANY);

        if (bind(sockFd_, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
            std::cerr << "Failed to bind SAP socket" << '\n';
            closeSocket();
            return false;
        }

        // Join both SAP groups in use in the wild:
        //  - 224.2.127.254 — RFC 2974 SAPv2 global scope, the original.
        //  - 239.255.255.255 — the address AES67 uses, and (confirmed by
        //    inspecting Dante Controller's libDanteController) what Dante
        //    announces AES67 sessions on. Listening only on the RFC address
        //    (as this once did) meant Dante and other AES67 gear were never
        //    discovered at all — the profile could enforce Dante's rules but
        //    the listener couldn't hear it.
        // Joining at least one must succeed; a group that fails to join is
        // logged and skipped rather than failing the whole listener.
        // The interface to join on: the one the audio is on when the caller
        // named it, and the kernel's choice when it did not.
        in_addr joinInterface{};
        joinInterface.s_addr = htonl(INADDR_ANY);
        if (!interfaceIP.empty()) {
            const in_addr_t parsed = inet_addr(interfaceIP.c_str());
            if (parsed != INADDR_NONE) {
                joinInterface.s_addr = parsed;
            } else {
                std::cerr << "SAP: interface address '" << interfaceIP
                          << "' is not an IPv4 literal — joining on any interface" << '\n';
            }
        }

        hearOwnMulticastOnly(sockFd_);
        const char* groups[] = {"224.2.127.254", "239.255.255.255"};
        int joined = 0;
        for (const char* group : groups) {
            struct ip_mreq mreq;
            mreq.imr_multiaddr.s_addr = inet_addr(group);
            mreq.imr_interface = joinInterface;
            if (setsockopt(sockFd_, IPPROTO_IP, IP_ADD_MEMBERSHIP, &mreq, sizeof(mreq)) == 0) {
                ++joined;
            } else {
                std::cerr << "SAP: could not join multicast group " << group << '\n';
            }
        }
        if (joined == 0) {
            std::cerr << "Failed to join any SAP multicast group" << '\n';
            closeSocket();
            return false;
        }

        // Keep those memberships alive across an interface flap.
        for (const char* group : groups) {
            rejoiner_.add(sockFd_, group, joinInterface);
        }

        return true;
    }
    
    bool start() {
        if (running_ || sockFd_ < 0) {
            return false;
        }
        
        running_ = true;
        listenThread_ = std::thread(&Impl::listenLoop, this);
        
        return true;
    }
    
    void stop() {
        running_ = false;

        // Unblock the listen thread first. It's parked in a blocking
        // recvfrom() that only wakes on a packet — on a quiet network that
        // could be tens of seconds away, or never — so joining before
        // waking it would hang stop() (and the driver shutdown that now
        // calls it). shutdown() makes the in-flight recvfrom() return.
        if (sockFd_ >= 0) {
            ::shutdown(sockFd_, SHUT_RDWR);
        }

        if (listenThread_.joinable()) {
            listenThread_.join();
        }

        closeSocket();
    }
    
    void registerAnnouncementCallback(const SAPAnnouncementCallback& callback) {
        std::lock_guard<std::mutex> lock(callbacksMutex_);
        callbacks_.push_back(callback);
    }
    
    void registerPeriodicCallback(const std::function<void()>& callback) {
        std::lock_guard<std::mutex> lock(callbacksMutex_);
        periodic_.push_back(callback);
    }

    std::vector<SAPAnnouncement> getDiscoveredStreams() const {
        std::lock_guard<std::mutex> lock(discoveredStreamsMutex_);
        return discoveredStreams_.current(std::chrono::steady_clock::now());
    }

private:
    /// With no thread on it. The object can be initialized again afterwards.
    void closeSocket() {
        if (sockFd_ >= 0) close(sockFd_);
        sockFd_ = -1;
        rejoiner_.clear();  // its memberships were that socket's
    }

    void listenLoop() {
        char buffer[2048];
        std::chrono::steady_clock::time_point nextPeriodic{};

        while (running_) {
            const auto now = std::chrono::steady_clock::now();
            rejoiner_.maybeRejoin(now);
            if (now >= nextPeriodic) {
                nextPeriodic = now + std::chrono::seconds(1);
                std::lock_guard<std::mutex> lock(callbacksMutex_);
                for (const auto& callback : periodic_) callback();
            }

            struct sockaddr_in srcAddr;
            socklen_t addrLen = sizeof(srcAddr);
            
            ssize_t bytesRead = recvfrom(sockFd_, buffer, sizeof(buffer)-1, 0,
                                        reinterpret_cast<struct sockaddr*>(&srcAddr), &addrLen);
            
            if (bytesRead > 0) {
                buffer[bytesRead] = '\0';
                
                // Parse the SAP announcement
                SAPAnnouncement announcement = parseSAPAnnouncement(buffer, bytesRead, 
                                                                   inet_ntoa(srcAddr.sin_addr));
                
                // Act on real announcements (valid SDP) and on deletions
                // (which carry no SDP but do carry identity).
                if (announcement.isDeletion) {
                    std::vector<SAPAnnouncement> told;
                    {
                        std::lock_guard<std::mutex> lock(discoveredStreamsMutex_);
                        told = discoveredStreams_.withdraw(announcement);
                    }
                    for (const SAPAnnouncement& one : told) callBack(one);
                } else if (!announcement.sessionDescription.empty()) {
                    {
                        std::lock_guard<std::mutex> lock(discoveredStreamsMutex_);
                        announcement.isRepeat = !discoveredStreams_.take(announcement);
                    }

                    // Marked, so that a repeat (every 30 s per announcer) does
                    // not look like a new discovery.
                    callBack(announcement);
                }
            }
        }
    }

    void callBack(const SAPAnnouncement& announcement) {
        std::lock_guard<std::mutex> lock(callbacksMutex_);
        for (const auto& callback : callbacks_) {
            callback(announcement);
        }
    }
    
    SAPAnnouncement parseSAPAnnouncement(const char* data, size_t length,
                                         const std::string& sourceAddress) {
        return SAPListener::parseAnnouncement(data, length, sourceAddress);
    }

    std::atomic<bool> running_;
    int sockFd_{-1};
    std::thread listenThread_;
    MulticastRejoiner rejoiner_;
    
    mutable std::mutex callbacksMutex_;
    std::vector<SAPAnnouncementCallback> callbacks_;
    std::vector<std::function<void()>> periodic_;
    
    mutable std::mutex discoveredStreamsMutex_;
    SAPSessionList discoveredStreams_;
};

namespace {

/// Pull the session name, connection address, media port and PTP domain out of
/// an SDP body. Free function rather than a member: parseAnnouncement is static, and
/// this is the only thing it needs.
///
/// SDPParser's answer when it has one, so that what is listed is what would be
/// opened. A description it refuses -- no rtpmap, an encoding this driver does
/// not carry -- is still a session somebody announced, and is listed under the
/// fields that can be read of it, by the parser's own rules.
void parseSDPInfo(const std::string& sdp, SAPAnnouncement& announcement) {
    const auto opened = SDPParser::parseString(sdp);
    const SDPSession session = opened ? *opened : SDPParser::parseReadable(sdp);
    announcement.sessionName = session.sessionName;
    announcement.multicastAddress = session.connectionAddress;
    announcement.port = session.port;
    announcement.ptpDomain = session.ptpDomain;
}

} // namespace

// Two packets describe the same session when they came from the same host and
// their SAP identity matches (Message ID Hash + originating source, present in
// announcements and deletions alike). The host has to be asked for because the
// rest is in the packet, for anybody to copy: a copy took the place of the
// real announcement. When the sender supplied no hash, falls back to the
// session name together with the o= line, which names a session globally
// whatever its version (RFC 4566 §5.2). Where an id of 0 makes that line name
// none, the name tells, and for a session with no name of its own (§5.3) the
// line as it is. One that has neither never matches, so an unnamed session
// can't be confused with another unnamed one.
bool SAPListener::sameSession(const SAPAnnouncement& a, const SAPAnnouncement& b) {
    if (a.sourceAddress != b.sourceAddress) return false;
    if (a.msgIdHash != 0 && b.msgIdHash != 0) {
        return a.msgIdHash == b.msgIdHash &&
               a.originatingSource == b.originatingSource;
    }
    if (a.sessionName != b.sessionName) return false;
    if (a.origin.hasSessionId() && b.origin.hasSessionId()) return a.origin == b.origin;
    if (SDPFields::isMeaningfulSessionName(a.sessionName)) return true;

    return !a.origin.isEmpty() && a.origin == b.origin;
}

SAPAnnouncement SAPListener::parseAnnouncement(const char* data, size_t length,
                                          const std::string& sourceAddress) {
    SAPAnnouncement announcement;
    announcement.sourceAddress = sourceAddress;
    announcement.lastSeen = std::chrono::steady_clock::now();

    // SAP header (RFC 2974) minimum: 4 bytes + 4 bytes originating source
    // Byte 0: V(3) | A(1) | R(1) | T(1) | E(1) | C(1)
    // Byte 1: Auth length
    // Bytes 2-3: Message ID Hash
    // Bytes 4-7: Originating source (IPv4, A = 0)
    // Bytes 4-19: Originating source (IPv6, A = 1)
    static constexpr size_t kMinSAPHeaderSize = 4;
    static constexpr size_t kMaxSAPPacketSize = 4096; // Reasonable upper bound

    if (length < kMinSAPHeaderSize || length > kMaxSAPPacketSize) {
        return announcement; // Reject undersized or oversized packets
    }

    // Validate SAP version (must be 1, in bits 5-7 of byte 0)
    uint8_t sapHeader = static_cast<uint8_t>(data[0]);
    uint8_t version = (sapHeader >> 5) & 0x07;
    if (version != 1) {
        return announcement; // Unknown SAP version
    }

    // Type bit: 0 = announcement, 1 = deletion.
    announcement.isDeletion = ((sapHeader >> 2) & 0x01) != 0;

    // Stable identity, present in both announcements and deletions:
    // Message ID Hash (bytes 2-3) and originating source, whose length the
    // address type bit gives (RFC 2974 §6).
    // Needs the full header; below the minimum we can't identify
    // it, so leave the hash at 0 and let the name-based fallback apply.
    const bool sourceIsIPv6 = (sapHeader & 0x10) != 0;
    const size_t headerSize = 4 + (sourceIsIPv6 ? 16 : 4);
    if (length >= headerSize) {
        const uint8_t* u = reinterpret_cast<const uint8_t*>(data);
        announcement.msgIdHash = static_cast<uint16_t>((u[2] << 8) | u[3]);
        auto& source = announcement.originatingSource;
        if (sourceIsIPv6) {
            std::copy_n(u + 4, 16, source.begin());
        } else {
            source[10] = source[11] = 0xFF;
            std::copy_n(u + 4, 4, source.begin() + 12);
        }
    }

    // Check encryption and compression bits — we don't support them
    uint8_t encrypted = (sapHeader >> 1) & 0x01;
    uint8_t compressed = sapHeader & 0x01;
    if (encrypted || compressed) {
        return announcement; // Encrypted/compressed SAP not supported
    }

    // Auth length (number of 32-bit words of authentication data)
    uint8_t authLen = static_cast<uint8_t>(data[1]);

    // Calculate payload offset: header, originating source included, + authLen*4
    size_t payloadStart = headerSize + (static_cast<size_t>(authLen) * 4);
    if (payloadStart >= length) {
        return announcement; // No room for payload
    }

    // Payload must contain printable text (SDP). Reject binary garbage.
    size_t payloadLen = length - payloadStart;
    if (payloadLen < 5) { // Minimum valid SDP: "v=0\r\n"
        return announcement;
    }

    // RFC 2974 §6: the payload may start with its MIME type as a
    // NUL-terminated string, "application/sdp". Optional, and absent from
    // most AES67 gear, but Dante Controller's SapMessages writes it in every
    // packet it builds. It used to be kept as the first line of the session
    // description, which only worked because the SDP parser skips what it
    // does not recognise; the description a UI shows, or a file writes,
    // began with "application/sdp". An SDP starts with "v=", so a payload
    // that does not is looked at for a type first.
    // The check above refused anything shorter than five bytes, so the two
    // this reads are there.
    // That of a deletion is an "o=" line, whose own terminator is no type's.
    const bool startsAsText = data[payloadStart + 1] == '=' &&
                              (data[payloadStart] == 'v' ||
                               (announcement.isDeletion && data[payloadStart] == 'o'));
    if (!startsAsText) {
        const size_t probe = std::min<size_t>(payloadLen, 64);
        const char* nul = static_cast<const char*>(
            std::memchr(data + payloadStart, '\0', probe));
        if (nul != nullptr) {
            const size_t typeLen = static_cast<size_t>(nul - (data + payloadStart));
            payloadStart += typeLen + 1;
            payloadLen = length - payloadStart;
            if (payloadLen < 5) {
                return announcement;
            }
        }
    }

    // Some writers send the terminator of their string along with it. It would
    // be read as part of the last line.
    while (payloadLen > 0 && data[payloadStart + payloadLen - 1] == '\0') --payloadLen;

    // The payload should be an SDP description
    std::string sdpContent(data + payloadStart, payloadLen);

    // A deletion carries only enough to identify the session, not a full SDP:
    // its o= line (RFC 2974 sec 6), sometimes a longer body and sometimes none.
    // So this comes before the check below, which would reject it for lacking
    // "v=0" — which is how this listener used to drop deletions entirely,
    // leaving the session to time out instead of going when told.
    if (announcement.isDeletion) {
        announcement.origin = SessionDirectory::originOf(sdpContent);
        return announcement;
    }

    // Basic SDP sanity check: must start with "v=0" or contain "v=0"
    if (sdpContent.find("v=0") == std::string::npos) {
        return announcement; // Not valid SDP
    }

    announcement.sessionDescription = sdpContent;
    announcement.origin = SessionDirectory::originOf(sdpContent);

    // Parse basic SDP information
    parseSDPInfo(sdpContent, announcement);

    return announcement;
}


SAPListener::SAPListener() : pimpl_(std::make_unique<Impl>()) {
}

SAPListener::~SAPListener() = default;

bool SAPListener::initialize(const std::string& interfaceIP) {
    return pimpl_->initialize(interfaceIP);
}

bool SAPListener::start() {
    return pimpl_->start();
}

void SAPListener::stop() {
    pimpl_->stop();
}

void SAPListener::registerAnnouncementCallback(const SAPAnnouncementCallback& callback) {
    pimpl_->registerAnnouncementCallback(callback);
}

void SAPListener::registerPeriodicCallback(const std::function<void()>& callback) {
    pimpl_->registerPeriodicCallback(callback);
}

std::vector<SAPAnnouncement> SAPListener::getDiscoveredStreams() const {
    return pimpl_->getDiscoveredStreams();
}

} // namespace AES67