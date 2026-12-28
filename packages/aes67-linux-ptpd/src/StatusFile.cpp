#include "StatusFile.h"

#include "NetworkEngine/JsonEscape.h"

#include <unistd.h>

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace AES67::LinuxPtpd {
namespace {

std::string quoted(const std::string& text) { return "\"" + jsonEscape(text) + "\""; }

std::string truth(bool value) { return value ? "true" : "false"; }

std::string grandmasterOf(const PortStatus& status) {
    if (!status.inCharge) return "null";
    const PTPAnnounceData& master = *status.inCharge;
    return "{\"identity\": " + quoted(master.grandmasterId().toString()) +
           ", \"self\": " + truth(master.grandmasterId() == status.clockIdentity) +
           ", \"priority1\": " + std::to_string(master.dataset.priority1) +
           ", \"clockClass\": " + std::to_string(master.dataset.clockClass) + "}";
}

/// What a reader is told of at once: everything that is not measured or
/// counted.
std::string stateOf(const PortStatus& status) {
    return "  \"role\": " + quoted(nameOf(status.role)) +
           ",\n  \"interface\": " + quoted(status.interfaceName) +
           ",\n  \"link\": " +
           truth(status.role != PortRole::NoLink && status.role != PortRole::Stopped) +
           ",\n  \"preset\": " + quoted(status.presetName) +
           ",\n  \"profile\": " + quoted(status.profileName) +
           ",\n  \"domain\": " + std::to_string(status.domain) +
           ",\n  \"priority1\": " + std::to_string(status.priority1) +
           ",\n  \"clockClass\": " + std::to_string(status.clockClass) +
           ",\n  \"clock\": " + quoted(status.clockName) +
           ",\n  \"timestamps\": " + quoted(status.hardwareTimestamps ? "hardware" : "software") +
           ",\n  \"transmitTimestampsMissing\": " + truth(status.transmitTimestampsMissing) +
           ",\n  \"clockIdentity\": " + quoted(status.clockIdentity.toString()) +
           ",\n  \"grandmaster\": " + grandmasterOf(status) +
           ",\n  \"reference\": {\"state\": " + quoted(nameOf(status.reference.state())) +
           ", \"locked\": " + truth(status.reference.locked);
}

}  // namespace

std::string statusJson(const PortStatus& status, uint64_t counter,
                       std::chrono::steady_clock::time_point now) {
    const auto monotonicMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
    const ReferenceStatus& reference = status.reference;
    const PortCounters& messages = status.counters;
    char drift[64];
    std::snprintf(drift, sizeof(drift), "%.1f", reference.driftNsps);

    return "{\n  \"version\": 1,\n  \"pid\": " + std::to_string(::getpid()) +
           ",\n  \"counter\": " + std::to_string(counter) +
           ",\n  \"monotonicMs\": " + std::to_string(monotonicMs) + ",\n" + stateOf(status) +
           ", \"offsetNs\": " + std::to_string(reference.offsetNs) +
           ", \"driftNsps\": " + drift +
           ", \"edges\": " + std::to_string(reference.edges) +
           ", \"dropped\": " + std::to_string(reference.rejected) + ", \"lastEdgeAgeMs\": " +
           (reference.haveEdge ? std::to_string(std::llround(reference.secondsSinceEdge * 1000))
                               : "null") +
           "},\n  \"messages\": {\"announce\": " + std::to_string(messages.announces) +
           ", \"sync\": " + std::to_string(messages.syncs) +
           ", \"delayResp\": " + std::to_string(messages.delayResponses) +
           ", \"syncWithoutFollowUp\": " + std::to_string(messages.syncsWithoutFollowUp) +
           ", \"malformed\": " + std::to_string(messages.malformed) +
           ", \"requestsWithoutTimestamp\": " + std::to_string(messages.unstampedRequests) +
           ", \"peerDelayRequests\": " + std::to_string(messages.peerDelayRequests) +
           ", \"truncatedPackets\": " + std::to_string(status.truncatedPackets) + "}\n}\n";
}

void StatusFile::update(const PortStatus& status, TimePoint now) {
    if (now < nextWrite_ && stateOf(status) == lastState_) return;
    write(status, now);
}

bool StatusFile::write(const PortStatus& status, TimePoint now) {
    lastState_ = stateOf(status);
    nextWrite_ = now + std::chrono::seconds(1);

    const std::string text = statusJson(status, ++counter_, now);
    const std::string beside = path_ + ".tmp";
    std::FILE* file = std::fopen(beside.c_str(), "w");
    bool done = file != nullptr && std::fputs(text.c_str(), file) >= 0;
    if (file != nullptr) done = std::fclose(file) == 0 && done;
    done = done && std::rename(beside.c_str(), path_.c_str()) == 0;

    // Once, and again after it has worked: a full disk is no reason to fill
    // the log too.
    if (!done && !failed_) {
        std::fprintf(stderr, "[ptpd] status file %s: %s\n", path_.c_str(), std::strerror(errno));
    }
    failed_ = !done;
    return done;
}

}  // namespace AES67::LinuxPtpd
