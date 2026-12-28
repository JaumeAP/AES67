//
// SAPToDirectory.h
// AES67 macOS Driver
//
// What a SAPListener hears, as the one directory of sessions takes it. The
// driver and the bridge of the applications both list their sessions this way.
//
#pragma once

#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/Discovery/SessionDirectory.h"

#include <chrono>

namespace AES67 {

/// A deletion is the announcer saying that the session is finished, with the
/// announcement it withdraws: see SAPSessionList::withdraw(). A packet that
/// described nothing changes nothing.
inline void offerAnnouncement(SessionDirectory& directory, const SAPAnnouncement& heard) {
    if (heard.isDeletion) {
        directory.forget(SessionDirectory::identityOf(heard.sessionDescription,
                                                      heard.multicastAddress, heard.port),
                         heard.sourceAddress);
        return;
    }
    if (heard.sessionDescription.empty()) return;

    DiscoveredSessionEntry entry;
    entry.sessionName = heard.sessionName;
    entry.sourceAddress = heard.sourceAddress;
    entry.multicastAddress = heard.multicastAddress;
    entry.port = heard.port;
    entry.ptpDomain = heard.ptpDomain;
    entry.sessionDescription = heard.sessionDescription;
    entry.sources = {DiscoverySource::SAP};
    entry.isRepeat = heard.isRepeat;
    directory.offer(entry, heard.lastSeen);
}

} // namespace AES67
