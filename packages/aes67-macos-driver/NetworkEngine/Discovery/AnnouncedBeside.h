//
// AnnouncedBeside.h
// AES67 macOS Driver
//
// What else a host announces under the name of a session that is news. A sink
// that takes one of these stays with it: StreamManager::
// updateReceiveStreamsFromAnnouncement().
//
#pragma once

#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/SAPListener.h"

#include <utility>
#include <vector>

namespace AES67 {

/// `announced` is all that is announced now, as SAPListener gives it.
inline std::vector<SDPSession> announcedBeside(const SAPAnnouncement& news,
                                               const std::vector<SAPAnnouncement>& announced) {
    std::vector<SDPSession> beside;
    for (const SAPAnnouncement& other : announced) {
        if (other.sourceAddress != news.sourceAddress || other.sessionName != news.sessionName ||
            other.sessionDescription == news.sessionDescription) {
            continue;
        }
        if (auto session = SDPParser::parseString(other.sessionDescription)) {
            beside.push_back(std::move(*session));
        }
    }
    return beside;
}

} // namespace AES67
