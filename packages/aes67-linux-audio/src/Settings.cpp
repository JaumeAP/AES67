#include "Settings.h"

#include "Driver/SDPFields.h"
#include "JsonKeys.h"
#include "NetworkEngine/Discovery/SDPFetcher.h"
#include "NetworkEngine/RTP/PacketBudget.h"
#include "StreamClock.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>

namespace AES67::LinuxAudio {
namespace {

using Ravenna::JsonValue;

constexpr long kMostChannels = Settings::kMostChannels;
constexpr size_t kChannelsEveryReceiverTakes = 8;
constexpr std::array<long, 3> kRates{44100, 48000, 96000};

/// The packet times of AES67-2018 sec 7.2: 1 ms, and the four recommended
/// beside it.
constexpr std::array<uint32_t, 5> kPacketTimesUs{125, 250, 333, 1000, 4000};

unsigned rateOf(JsonKeys& keys) {
    const long rate = keys.number("rate", 1, 1000000, 48000);
    if (std::find(kRates.begin(), kRates.end(), rate) == kRates.end()) {
        throw SettingsFault(keys.pathOf("rate"), "has to be 44100, 48000 or 96000");
    }
    return static_cast<unsigned>(rate);
}

CardSettings cardFrom(const JsonValue& json, const std::string& path) {
    JsonKeys keys(json, path);
    CardSettings card;
    card.device = keys.text("device");
    card.rate = rateOf(keys);
    card.channels = static_cast<unsigned>(keys.number("channels", 1, kMostChannels, 2));
    if (const std::string name = keys.text("format", "auto"); name != "auto") {
        card.format = formatFromName(name);
        if (!card.format) {
            throw SettingsFault(keys.pathOf("format"),
                                "has to be S32_LE, S24_3LE, S24_LE, FLOAT_LE, S16_LE or auto");
        }
    }
    card.period = static_cast<unsigned>(keys.number("period", 16, 4096, 256));
    if (keys.has("buffer")) {
        card.buffer = static_cast<unsigned>(keys.number("buffer", 32, 65536, 0));
        if (card.buffer < 2 * card.period) {
            throw SettingsFault(keys.pathOf("buffer"), "has to hold two periods at least");
        }
    }
    keys.refuseOthers();
    return card;
}

/// "00-1D-C1-FF-FE-12-34-56", with colons for dashes and small letters taken as
/// well.
std::string grandmasterOf(const std::string& path, std::string text) {
    text = asRefclkIdentity(text);
    bool good = text.size() == 23;
    for (size_t i = 0; good && i < text.size(); ++i) {
        const bool digit = (text[i] >= '0' && text[i] <= '9') || (text[i] >= 'A' && text[i] <= 'F');
        good = i % 3 == 2 ? text[i] == '-' : digit;
    }
    if (!good) {
        throw SettingsFault(path, "has to be eight pairs of hexadecimal digits, "
                                  "\"00-1D-C1-FF-FE-12-34-56\"");
    }
    return text;
}

ClockSettings clockFrom(JsonKeys& keys) {
    ClockSettings clock;
    const std::string kind = keys.text("clock", "ptp");
    if (kind != "ptp" && kind != "system") {
        throw SettingsFault("clock", "has to be \"ptp\" or \"system\"");
    }
    clock.ptp = kind == "ptp";
    clock.domain = static_cast<int>(keys.number("domain", 0, 127, 0));
    clock.taiOffset = static_cast<int>(keys.number("tai_offset", 0, 100, clock.taiOffset));
    if (keys.has("grandmaster")) {
        if (clock.ptp) {
            throw SettingsFault("grandmaster", "is found out by \"clock\": \"ptp\"; it goes with "
                                               "\"system\", which cannot know it");
        }
        clock.grandmaster = grandmasterOf("grandmaster", keys.text("grandmaster"));
    }
    return clock;
}

/// {"1": 1, "2": 2}: on the card's channel, which of the stream's.
std::vector<ChannelRoute> routesFrom(const JsonValue& json, const std::string& path,
                                     const CardSettings& card) {
    if (!json.isObject() || json.asObject().empty()) {
        throw SettingsFault(path, "has to say which of the stream's channels goes to each of "
                                  "the card's, {\"1\": 1, \"2\": 2}");
    }
    std::vector<ChannelRoute> routes;
    for (const auto& [key, streamChannel] : json.asObject()) {
        const auto cardChannel = SDPFields::parseDecimal(key, card.channels);
        if (!cardChannel || *cardChannel == 0) {
            throw SettingsFault(path + "." + key, "is not one of the card's " +
                                                      std::to_string(card.channels) + " channels");
        }
        const long from = wholeNumber(streamChannel, path + "." + key, 1, kMostChannels);
        routes.push_back({static_cast<uint16_t>(from - 1),
                          static_cast<uint16_t>(*cardChannel - 1)});
    }
    std::sort(routes.begin(), routes.end(), [](const ChannelRoute& a, const ChannelRoute& b) {
        return a.deviceChannel < b.deviceChannel;
    });
    return routes;
}

ReceiverSettings receiverFrom(const JsonValue& json, const std::string& path,
                              const CardSettings& card) {
    JsonKeys keys(json, path);
    ReceiverSettings receiver;
    const std::array<std::pair<const char*, DescribedBy>, 3> kinds{{
        {"session", DescribedBy::Session}, {"sdp", DescribedBy::File}, {"url", DescribedBy::Url}}};
    int given = 0;
    for (const auto& [key, kind] : kinds) {
        if (!keys.has(key)) continue;
        ++given;
        receiver.describedBy = kind;
        receiver.source = keys.text(key);
    }
    if (given != 1) {
        throw SettingsFault(path, "needs one of \"session\", \"sdp\" and \"url\", and only one");
    }
    if (receiver.describedBy == DescribedBy::Url) {
        SDPFetcher::URLParts parts;
        if (!SDPFetcher::parseURL(receiver.source, parts) ||
            (parts.scheme != "http" && parts.scheme != "rtsp")) {
            throw SettingsFault(keys.pathOf("url"), "has to start with http:// or rtsp://");
        }
    }
    receiver.name = keys.text("name", receiver.source);
    receiver.routes = routesFrom(keys.value("channels"), keys.pathOf("channels"), card);
    receiver.delayMs = static_cast<unsigned>(keys.number("delay_ms", 0, 1000, 0));
    keys.refuseOthers();
    return receiver;
}

uint32_t packetTimeOf(JsonKeys& keys) {
    if (!keys.has("ptime_ms")) return 1000;
    const JsonValue& value = keys.value("ptime_ms");
    const double us = value.asNumber() * 1000.0;
    for (const uint32_t allowed : kPacketTimesUs) {
        if (value.isNumber() && std::abs(us - allowed) < 0.5) return allowed;
    }
    throw SettingsFault(keys.pathOf("ptime_ms"), "has to be 0.125, 0.25, 0.333, 1 or 4");
}

/// How long the packets of these times really last. At 44.1 kHz they have as
/// many frames as at 48 (AES67-2018 sec 7.2), 48 for 1 ms, and that takes a
/// little longer, 1.088 ms, which is what the description says.
uint32_t realPacketTime(uint32_t ptimeUs, uint32_t rate) {
    if (rate != 44100) return ptimeUs;
    const uint32_t frames = PacketBudget::framesPerPacket(48000, ptimeUs, 0);
    return (frames * 1'000'000 + rate / 2) / rate;
}

SenderSettings senderFrom(const JsonValue& json, const std::string& path,
                          const CardSettings& card) {
    JsonKeys keys(json, path);
    SenderSettings sender;
    sender.name = keys.text("name");
    sender.address = keys.text("address");
    if (!SDPFields::isIPv4Literal(sender.address) || sender.address == "0.0.0.0") {
        throw SettingsFault(keys.pathOf("address"), "has to be an IPv4 address");
    }
    sender.port = static_cast<uint16_t>(keys.number("port", 1024, 65534, 5004));
    sender.encoding = keys.text("encoding", "L24");
    if (sender.encoding != "L24" && sender.encoding != "L16") {
        throw SettingsFault(keys.pathOf("encoding"), "has to be L24 or L16");
    }
    sender.rate = rateOf(keys);
    sender.ptimeUs = realPacketTime(packetTimeOf(keys), sender.rate);

    const JsonValue& channels = keys.value("channels");
    if (!channels.isArray() || channels.asArray().empty()) {
        throw SettingsFault(keys.pathOf("channels"),
                            "has to list the card's channels to send, [1, 2]");
    }
    for (size_t i = 0; i < channels.asArray().size(); ++i) {
        const long channel = wholeNumber(channels.asArray()[i],
                                         keys.pathOf("channels") + "[" + std::to_string(i) + "]",
                                         1, static_cast<long>(card.channels));
        sender.channels.push_back(static_cast<size_t>(channel - 1));
    }
    const uint32_t frames = PacketBudget::framesPerPacket(sender.rate, sender.ptimeUs, 0);
    const size_t bytes = PacketBudget::bytesPerSample(sender.encoding);
    const size_t most = std::min<size_t>(StreamChannelMapper::kMaxChannelsPerFlow,
                                         PacketBudget::maxChannelsPerPacket(bytes, frames));
    if (sender.channels.size() > most) {
        throw SettingsFault(keys.pathOf("channels"),
                            "a packet of this length has room for " + std::to_string(most) +
                                "; send several streams or a shorter ptime_ms");
    }
    keys.refuseOthers();
    // Allowed, but a receiver only has to take 1 to 8 (AES67-2018 sec 7).
    if (sender.channels.size() > kChannelsEveryReceiverTakes) {
        std::cerr << "warning: " << keys.pathOf("channels") << ": " << sender.channels.size()
                  << " channels in one stream; an AES67 receiver only has to take up to "
                  << kChannelsEveryReceiverTakes << '\n';
    }
    return sender;
}

/// The entries of "receivers" or "senders", none when it is not there.
std::vector<JsonValue> entriesOf(JsonKeys& keys, const std::string& key) {
    if (!keys.has(key)) return {};
    if (!keys.value(key).isArray()) throw SettingsFault(key, "has to be a list, [ ... ]");
    return keys.value(key).asArray();
}

std::string entryPath(const std::string& key, size_t index) {
    return key + "[" + std::to_string(index) + "]";
}

void readReceivers(JsonKeys& keys, Settings& settings) {
    std::map<uint16_t, std::string> takenBy;
    std::set<std::string> names;
    const auto entries = entriesOf(keys, "receivers");
    if (!entries.empty() && !settings.playback) {
        throw SettingsFault("playback", "is missing, and there are receivers to play");
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        const std::string path = entryPath("receivers", i);
        ReceiverSettings receiver = receiverFrom(entries[i], path, *settings.playback);
        if (!names.insert(receiver.name).second) {
            throw SettingsFault(path + ".name", "\"" + receiver.name + "\" is there already");
        }
        for (const ChannelRoute& route : receiver.routes) {
            const auto [at, fresh] = takenBy.emplace(route.deviceChannel, path);
            if (!fresh) {
                throw SettingsFault(path + ".channels",
                                    "channel " + std::to_string(route.deviceChannel + 1) +
                                        " of the card is " + at->second + "'s already");
            }
        }
        settings.receivers.push_back(std::move(receiver));
    }
}

void readSenders(JsonKeys& keys, Settings& settings) {
    std::set<std::string> names;
    std::set<std::pair<std::string, uint16_t>> destinations;
    size_t channels = 0;
    const auto entries = entriesOf(keys, "senders");
    if (!entries.empty() && !settings.capture) {
        throw SettingsFault("capture", "is missing, and there are senders to feed");
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        const std::string path = entryPath("senders", i);
        SenderSettings sender = senderFrom(entries[i], path, *settings.capture);
        if (!names.insert(sender.name).second) {
            throw SettingsFault(path + ".name", "\"" + sender.name + "\" is there already");
        }
        if (!destinations.emplace(sender.address, sender.port).second) {
            throw SettingsFault(path + ".address", "another sender uses this address and port");
        }
        channels += sender.channels.size();
        if (channels > static_cast<size_t>(kMostChannels)) {
            throw SettingsFault(path + ".channels", "makes more than " +
                                                        std::to_string(kMostChannels) +
                                                        " channels sent altogether");
        }
        settings.senders.push_back(std::move(sender));
    }
}

/// "... at offset 123" with the line it is on, which an editor can go to.
std::string withLine(const std::string& text, const std::string& error) {
    const std::string marker = "at offset ";
    const auto at = error.rfind(marker);
    if (at == std::string::npos) return error;
    const auto offset = SDPFields::parseDecimal(error.substr(at + marker.size()), text.size());
    if (!offset) return error;
    const auto lines = std::count(text.begin(),
                                  text.begin() + static_cast<std::ptrdiff_t>(*offset), '\n');
    return "line " + std::to_string(lines + 1) + ": " + error;
}

}  // namespace

std::optional<Settings> parseSettings(const std::string& text, std::string& error) {
    JsonValue json;
    if (!Ravenna::parseJson(text, json, error, Ravenna::RepeatedNames::Refused)) {
        error = withLine(text, error);
        return std::nullopt;
    }
    try {
        JsonKeys keys(json, "");
        Settings settings;
        settings.interfaceName = keys.text("interface");
        settings.clock = clockFrom(keys);
        settings.statusPort = static_cast<uint16_t>(keys.number("status_port", 0, 65535, 0));
        if (keys.has("playback")) settings.playback = cardFrom(keys.value("playback"), "playback");
        if (keys.has("capture")) settings.capture = cardFrom(keys.value("capture"), "capture");
        readReceivers(keys, settings);
        readSenders(keys, settings);
        keys.refuseOthers();
        error.clear();
        return settings;
    } catch (const SettingsFault& fault) {
        error = fault.what();
        return std::nullopt;
    }
}

std::optional<Settings> readSettings(const std::string& path, std::string& error) {
    std::ifstream file(path, std::ios::binary);
    std::ostringstream text;
    if (!file || !(text << file.rdbuf())) {
        error = "cannot be read";
        return std::nullopt;
    }
    return parseSettings(text.str(), error);
}

}  // namespace AES67::LinuxAudio
