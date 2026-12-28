//
// AnnouncedBeside.h
// AES67 macOS Driver
//
// What else a host announces under the name of a session that is heard. A sink
// that takes one of these stays with it while its packets arrive: StreamManager::
// updateReceiveStreamsFromAnnouncement().
//
#pragma once

#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/SinkFollow.h"

#include <utility>
#include <vector>

namespace AES67 {

/// `announced` is all that is announced now, as SAPListener gives it.
inline std::vector<AnnouncedSession> announcedBeside(
    const SAPAnnouncement& heard, const std::vector<SAPAnnouncement>& announced) {
    std::vector<AnnouncedSession> beside;
    for (const SAPAnnouncement& other : announced) {
        if (other.sourceAddress != heard.sourceAddress || other.sessionName != heard.sessionName ||
            other.sessionDescription == heard.sessionDescription) {
            continue;
        }
        if (auto session = SDPParser::parseString(other.sessionDescription)) {
            beside.emplace_back(std::move(*session), other.lastSeen);
        }
    }
    return beside;
}

} // namespace AES67
