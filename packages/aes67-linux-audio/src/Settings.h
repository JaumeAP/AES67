//
// Settings.h
// AES67 Linux audio
//
// What the configuration file says, once read and checked. Channels count from
// 1 in the file, as they do on the card's front, and from 0 here.
//
#pragma once

#include "AudioCard.h"
#include "NetworkEngine/StreamChannelMapper.h"
#include "Ravenna/TaiClock.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace AES67::LinuxAudio {

struct ClockSettings {
    bool ptp{true};   ///< PTP in this program, or else the system's own clock
    int domain{0};
    int taiOffset{static_cast<int>(Ravenna::kTaiMinusUtcSeconds)};  ///< when the kernel has none
    std::string grandmaster;  ///< whom the system clock follows, "00-1D-C1-FF-FE-12-34-56"

    bool operator==(const ClockSettings&) const = default;
};

/// Where a receiver learns what to receive.
enum class DescribedBy { Session, File, Url };

struct ReceiverSettings {
    std::string name;
    DescribedBy describedBy{DescribedBy::Session};
    std::string source;                ///< the session's name, the path or the URL
    std::vector<ChannelRoute> routes;  ///< deviceChannel is the card's
    unsigned delayMs{0};               ///< 0 for the receiver's own default

    bool operator==(const ReceiverSettings&) const = default;
};

struct SenderSettings {
    std::string name;
    std::string address;
    uint16_t port{5004};
    std::string encoding{"L24"};
    uint32_t rate{48000};
    uint32_t ptimeUs{1000};
    std::vector<size_t> channels;      ///< the card's, in the stream's order

    bool operator==(const SenderSettings&) const = default;
};

struct Settings {
    /// Of a card, and of all senders together. A receiver has a card channel
    /// that no other has, so neither side has more streams than this.
    static constexpr size_t kMostChannels = StreamChannelMapper::kMaxDeviceChannels;

    std::string interfaceName;
    ClockSettings clock;
    uint16_t statusPort{0};
    std::optional<CardSettings> playback;
    std::optional<CardSettings> capture;
    std::vector<ReceiverSettings> receivers;
    std::vector<SenderSettings> senders;

    /// Whether going from one to the other touches streams only, if any. The
    /// status page is on its own and does not count.
    bool sameButForStreams(const Settings& other) const {
        return interfaceName == other.interfaceName && clock == other.clock &&
               playback == other.playback && capture == other.capture;
    }
};

/// Nothing, and why in `error`: the line for what is not JSON, and otherwise
/// the key, like "senders[0].port".
std::optional<Settings> parseSettings(const std::string& text, std::string& error);

std::optional<Settings> readSettings(const std::string& path, std::string& error);

}  // namespace AES67::LinuxAudio
