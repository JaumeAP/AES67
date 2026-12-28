//
// DiscardTogether.h
// AES67 core
// Empties the rings that one reader is about to read side by side.
//
#pragma once

#include <algorithm>
#include <cstddef>
#include <vector>

namespace AES67::RTP {

/// Discards what `channels` of `rings` hold and leaves all of them with the
/// same amount, so that they stay in step. Whoever writes them writes one after
/// the other: emptied in the middle of that, some would keep a block the others
/// have lost, for as long as they are read. So `pause` gives the writer the time
/// to finish, and if they differ then it is done again.
///
/// For the reader, while it reads nothing. False when they still differ after
/// several times.
template <typename Rings, typename Pause>
bool discardTogether(Rings& rings, const std::vector<size_t>& channels, Pause pause) {
    for (int time = 0; time < 5; ++time) {
        for (const size_t channel : channels) rings[channel].discard();
        pause();
        if (std::all_of(channels.begin(), channels.end(), [&](size_t channel) {
                return rings[channel].available() == rings[channels.front()].available();
            })) {
            return true;
        }
    }
    return false;
}

} // namespace AES67::RTP
