//
// SessionDirectory.cpp
// AES67 macOS Driver
//

#include "NetworkEngine/Discovery/SessionDirectory.h"

#include "Driver/SDPFields.h"
#include "NetworkEngine/Discovery/SAPSessionTimeout.h"
#include "NetworkEngine/SinkFollow.h"

#include <algorithm>
#include <cstdint>
#include <sstream>
#include <tuple>

namespace AES67 {

const char* discoverySourceName(DiscoverySource source) {
    switch (source) {
        case DiscoverySource::SAP:  return "sap";
        case DiscoverySource::RTSP: return "rtsp";
        case DiscoverySource::NMOS: return "nmos";
    }
    return "unknown";
}

bool DiscoveredSessionEntry::heardBy(DiscoverySource source) const {
    return std::find(sources.begin(), sources.end(), source) != sources.end();
}

namespace {

/// The `o=` line's fields, or an empty vector when there is no such line.
std::vector<std::string> originFields(const std::string& sdp) {
    std::istringstream lines(sdp);
    std::string line;
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("o=", 0) == 0) return SDPFields::fieldsOf(line.substr(2));
    }
    return {};
}

/// Whether the host that told of the session is the one its `o=` line names.
bool isToldByItsOrigin(const DiscoveredSessionEntry& entry) {
    return isFromItsOrigin(SessionDirectory::originOf(entry.sessionDescription).address,
                           entry.sourceAddress);
}

/// What an announcement from another host than the listed one does.
enum class OtherHost { Ignored, Refreshes, TakesOver };

/// SAP goes to a group anybody can send to, and an `o=` line is easily copied.
/// So where the session's own host is known, by its announcement or by having
/// been asked over RTSP, nobody else has a say.
///
/// But an `o=` line may hold a host name or another address of the sender's
/// (RFC 4566 sec 5.2), and nothing then tells the sender at its new address
/// from a copy. There the host that is listed has the word for as long as it
/// is heard, and the next one after that. The entry's lastSeen is when it was
/// heard: of such an entry nobody else moves it.
///
/// Every case is in the table of TestSessionDirectory.cpp.
OtherHost whatAnotherHostDoes(const DiscoveredSessionEntry& known,
                              const DiscoveredSessionEntry& heard,
                              std::chrono::steady_clock::time_point now) {
    const bool isSettled = isToldByItsOrigin(known) || known.heardBy(DiscoverySource::RTSP);
    if (isToldByItsOrigin(heard)) return isSettled ? OtherHost::Refreshes : OtherHost::TakesOver;
    if (isSettled || now - known.lastSeen <= SessionDirectory::kHostTimeout) {
        return OtherHost::Ignored;
    }
    return OtherHost::TakesOver;
}

} // namespace

SessionOrigin SessionDirectory::originOf(const std::string& sdp) {
    const std::vector<std::string> origin = originFields(sdp);
    // <user> <sess-id> <sess-version> <nettype> <addrtype> <unicast-address>
    if (origin.size() < 6) return {};
    return {origin[0], origin[1], origin[5],
            SDPFields::parseDecimal(origin[2], UINT64_MAX).value_or(0)};
}

std::string SessionDirectory::identityOf(const std::string& sdp,
                                         const std::string& multicastAddress, int port) {
    return identityOf(originOf(sdp), multicastAddress, port);
}

std::string SessionDirectory::identityOf(const SessionOrigin& origin,
                                         const std::string& multicastAddress, int port) {
    const std::string destination = "c:" + multicastAddress + ":" + std::to_string(port);
    if (origin.isEmpty()) return destination;
    const std::string named = "o:" + origin.user + " " + origin.sessionId + " " + origin.address;
    return origin.hasSessionId() ? named : named + " " + destination;
}

void SessionDirectory::offer(const DiscoveredSessionEntry& entry,
                             std::chrono::steady_clock::time_point now) {
    std::lock_guard<std::mutex> lock(mutex_);
    // Here too and not only on reading: nobody may ever read, and what is over
    // has no say in what is heard now.
    dropExpired(now);

    const std::string identity = entry.identity.empty()
        ? identityOf(entry.sessionDescription, entry.multicastAddress, entry.port)
        : entry.identity;

    for (DiscoveredSessionEntry& existing : entries_) {
        if (existing.identity != identity) continue;
        OtherHost other = OtherHost::Refreshes;
        if (entry.heardBy(DiscoverySource::SAP) && entry.sourceAddress != existing.sourceAddress) {
            other = whatAnotherHostDoes(existing, entry, now);
        }
        if (other == OtherHost::Ignored) return;
        if (other == OtherHost::TakesOver) {
            // All of it, and what it does not say as well: a name or a port
            // left over would be the other host's.
            existing = entry;
            existing.identity = identity;
            existing.lastSeen = now;
            existing.isRefreshed = true;
            return;
        }

        existing.lastSeen = now;
        existing.isRefreshed = true;
        for (DiscoverySource source : entry.sources) {
            if (!existing.heardBy(source)) existing.sources.push_back(source);
        }
        if (entry.isRepeat) return;
        // The newer description wins: a session that changes what it says --
        // a rate, a channel count, an added a=framecount -- is the same
        // session saying something new, and the stale copy is the one that
        // would be subscribed to.
        if (!entry.sessionDescription.empty()) {
            existing.sessionDescription = entry.sessionDescription;
            // With it, and 0 as well: that may be where the session went back to.
            existing.ptpDomain = entry.ptpDomain;
        }
        if (SDPFields::isMeaningfulSessionName(entry.sessionName)) {
            existing.sessionName = entry.sessionName;
        }
        if (!entry.multicastAddress.empty()) existing.multicastAddress = entry.multicastAddress;
        if (entry.port != 0)                 existing.port = entry.port;
        if (!entry.sourceAddress.empty())    existing.sourceAddress = entry.sourceAddress;
        return;
    }

    // Chosen before the new one is there, which would otherwise be the one to
    // go, every time, among sessions that all repeat.
    if (entries_.size() >= kMost) {
        entries_.erase(std::min_element(
            entries_.begin(), entries_.end(),
            [](const DiscoveredSessionEntry& a, const DiscoveredSessionEntry& b) {
                return std::tie(a.isRefreshed, a.lastSeen) < std::tie(b.isRefreshed, b.lastSeen);
            }));
    }
    DiscoveredSessionEntry fresh = entry;
    fresh.identity = identity;
    fresh.lastSeen = now;
    entries_.push_back(std::move(fresh));
}

void SessionDirectory::dropExpired(std::chrono::steady_clock::time_point now) const {
    SAPSessionTimeout announced;
    for (const DiscoveredSessionEntry& entry : entries_) {
        if (entry.heardBy(DiscoverySource::SAP)) announced.add(entry.sessionDescription);
    }
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const DiscoveredSessionEntry& entry) {
                                      return now - entry.lastSeen >
                                             (entry.heardBy(DiscoverySource::SAP)
                                                  ? announced.value()
                                                  : kSessionTimeout);
                                  }),
                   entries_.end());
}

std::vector<DiscoveredSessionEntry> SessionDirectory::sessions(
    std::chrono::steady_clock::time_point now) const {
    std::lock_guard<std::mutex> lock(mutex_);
    dropExpired(now);

    // This list is what a person picks from, and nameless rows cannot be told
    // apart; where the audio is can. Only in the copy handed out: an entry
    // keeps the name it was announced with, and the address may still change.
    std::vector<DiscoveredSessionEntry> listed = entries_;
    for (DiscoveredSessionEntry& entry : listed) {
        if (entry.multicastAddress.empty()) continue;
        entry.sessionName =
            SDPFields::sessionLabel(entry.sessionName, entry.multicastAddress, entry.port);
    }
    return listed;
}

bool SessionDirectory::forget(const std::string& identity, const std::string& sourceAddress) {
    std::lock_guard<std::mutex> lock(mutex_);
    const size_t before = entries_.size();
    entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                                  [&](const DiscoveredSessionEntry& entry) {
                                      return entry.identity == identity &&
                                             (entry.sourceAddress == sourceAddress ||
                                              isFromItsOrigin(
                                                  originOf(entry.sessionDescription).address,
                                                  sourceAddress));
                                  }),
                   entries_.end());
    return entries_.size() != before;
}

size_t SessionDirectory::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

} // namespace AES67
