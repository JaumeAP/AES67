//
// FollowAnnounced.h
// AES67 macOS Driver
//
// What the driver has its receive streams do with what a SAPListener hears.
// Which of them move is for StreamManager to say, and for SinkFollower.
//
#pragma once

#include "Driver/DebugLog.h"
#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/AnnouncedBeside.h"
#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/SinkFollow.h"
#include "NetworkEngine/StreamManager.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace AES67 {

/// For each announcement that is heard, a repeat too: a stream has to know that
/// its own session is there. `announced` is all that is announced now, as
/// SAPListener gives it. Gives how many streams moved.
inline size_t followAnnouncement(StreamManager& manager, const SAPAnnouncement& heard,
                                 const std::vector<SAPAnnouncement>& announced) {
    if (heard.isDeletion) return 0;
    const auto parsed = SDPParser::parseString(heard.sessionDescription);
    if (!parsed) return 0;
    if (!isFromItsOrigin(*parsed, heard.sourceAddress)) {
        if (!heard.isRepeat) {
            AES67_LOGF("SAP announcement from %s claims origin '%s' — ignored for sink-follow",
                       heard.sourceAddress.c_str(), parsed->originAddress.c_str());
        }
        return 0;
    }
    return manager.updateReceiveStreamsFromAnnouncement({*parsed, heard.lastSeen},
                                                        announcedBeside(heard, announced));
}

/// For every second or so: a stream whose packets stopped after the other
/// session was announced does not wait until that is announced again.
inline size_t followForSilentStreams(StreamManager& manager,
                                     const std::vector<SAPAnnouncement>& announced) {
    size_t moved = 0;
    const std::vector<std::string> hosts = manager.hostsOfSilentStreams();
    for (const SAPAnnouncement& one : announced) {
        if (std::find(hosts.begin(), hosts.end(), one.sourceAddress) == hosts.end()) continue;
        SAPAnnouncement again = one;
        again.isRepeat = true;
        moved += followAnnouncement(manager, again, announced);
    }
    return moved;
}

} // namespace AES67
