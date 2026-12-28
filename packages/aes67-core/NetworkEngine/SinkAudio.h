/// @file SinkAudio.h
/// @brief What the packets a receive stream gets say about the session it takes.

#pragma once

#include <chrono>
#include <optional>

namespace AES67 {

/// How long after a packet a stream still counts as receiving.
inline constexpr std::chrono::seconds kSinkHeardFor{1};

/// How long a stream that listens gets no packets before its sender counts as
/// silent. Longer than the 5 s after which RTPReceiver joins its group again:
/// a membership this host lost is mended by then, and is not the sender's
/// silence.
inline constexpr std::chrono::seconds kSinkSilentAfter{6};

struct SinkAudio {
    using TimePoint = std::chrono::steady_clock::time_point;
    enum class State {
        NotListening,  ///< so there is nothing to judge by
        Waiting,       ///< none now, and not for long enough to say more
        Arriving,
        Silent,
    };
    State state{State::NotListening};
    /// When Waiting or Silent: the last packet, or when it began to listen.
    TimePoint silentSince{};

    /// From when it began to listen and when the last packet came, if either did.
    static SinkAudio at(TimePoint now, std::optional<TimePoint> listeningSince,
                        std::optional<TimePoint> lastPacket) {
        if (!listeningSince) return {};
        const bool isHeard = lastPacket && *lastPacket >= *listeningSince;
        const TimePoint since = isHeard ? *lastPacket : *listeningSince;
        if (now - since >= kSinkSilentAfter) return {State::Silent, since};
        if (isHeard && now - since < kSinkHeardFor) return {State::Arriving, {}};
        return {State::Waiting, since};
    }
};

} // namespace AES67
