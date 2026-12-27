#include "StatusReport.h"

#include "Ravenna/Json.h"

#include <cmath>
#include <utility>

namespace AES67::LinuxAudio {
namespace {

using Ravenna::JsonArray;
using Ravenna::JsonObject;
using Ravenna::JsonValue;

const char* stateName(ClockState state) {
    switch (state) {
        case ClockState::Locked: return "locked";
        case ClockState::Holdover: return "holdover";
        case ClockState::Unlocked: break;
    }
    return "unlocked";
}

JsonValue count(uint64_t value) { return static_cast<double>(value); }

JsonValue nanoseconds(const std::optional<int64_t>& value) {
    return value ? JsonValue(static_cast<double>(*value)) : JsonValue();
}

JsonValue hundredths(double value) { return std::round(value * 100.0) / 100.0; }

JsonValue asJson(const ClockStatus& clock) {
    return JsonObject{
        {"state", stateName(clock.state)},
        {"grandmaster", clock.grandmaster},
        {"offset_ns", nanoseconds(clock.offsetNs)},
        {"deviation_ns", nanoseconds(clock.deviationNs)},
        {"note", clock.note},
    };
}

JsonValue asJson(const std::optional<CardStatus>& card) {
    if (!card) return {};
    return JsonObject{
        {"state", card->running ? "running" : "closed"},
        {"rate", count(card->format.rate)},
        {"channels", count(card->format.channels)},
        {"format", card->format.period != 0 ? formatName(card->format.sample) : ""},
        {"period", count(card->format.period)},
        {"buffer", count(card->format.buffer)},
        {"xruns", count(card->xruns)},
        {"error", card->error},
    };
}

JsonValue asJson(const std::vector<StreamStatus>& streams) {
    JsonArray list;
    for (const StreamStatus& stream : streams) {
        list.push_back(JsonObject{
            {"name", stream.name},
            {"state", stream.state},
            {"error", stream.error},
            {"address", stream.address},
            {"format", stream.format},
            {"packets", count(stream.packets)},
            {"lost", count(stream.lost)},
            {"refused", count(stream.refused)},
            {"late", count(stream.late)},
            {"interruptions", count(stream.interruptions)},
            {"drift_ppm", hundredths(stream.driftPpm)},
            {"ring_frames", count(stream.fill)},
            {"ring_target", count(stream.target)},
        });
    }
    return list;
}

std::string withReason(const std::string& state, const std::string& reason) {
    return reason.empty() ? state : state + ": " + reason;
}

std::string cardLine(const CardStatus& card) {
    if (!card.running) return withReason("closed", card.error);
    return "running, " + std::string(formatName(card.format.sample)) + " at " +
           std::to_string(card.format.rate) + " Hz, " + std::to_string(card.format.channels) +
           " channels, period " + std::to_string(card.format.period) + ", buffer " +
           std::to_string(card.format.buffer);
}

/// Without what changes all the time: the note of a clock on its way to lock
/// carries its offset.
std::string clockLine(const ClockStatus& clock) {
    if (clock.state == ClockState::Locked) {
        return "locked" + (clock.grandmaster.empty() ? "" : " to " + clock.grandmaster);
    }
    if (clock.offsetNs) return std::string(stateName(clock.state)) + ", see /status";
    return withReason(stateName(clock.state), clock.note);
}

}  // namespace

std::string statusJson(const ServiceStatus& status) {
    const JsonObject all{
        {"interface", status.interfaceName},
        {"address", status.address},
        {"clock", asJson(status.clock)},
        {"playback", asJson(status.playback)},
        {"capture", asJson(status.capture)},
        {"receivers", asJson(status.receivers)},
        {"senders", asJson(status.senders)},
    };
    return JsonValue(all).serialise() + "\n";
}

std::vector<std::string> StatusLog::changes(const ServiceStatus& status) {
    std::map<std::string, std::string> now;
    now["clock"] = clockLine(status.clock);
    if (status.playback) now["playback card"] = cardLine(*status.playback);
    if (status.capture) now["capture card"] = cardLine(*status.capture);
    for (const auto& one : status.receivers) {
        now["receiver \"" + one.name + "\""] = withReason(one.state, one.error);
    }
    for (const auto& one : status.senders) {
        now["sender \"" + one.name + "\""] = withReason(one.state, one.error);
    }

    std::vector<std::string> lines;
    for (const auto& [part, line] : now) {
        const auto before = last_.find(part);
        if (before == last_.end() || before->second != line) lines.push_back(part + " " + line);
    }
    last_ = std::move(now);
    return lines;
}

}  // namespace AES67::LinuxAudio
