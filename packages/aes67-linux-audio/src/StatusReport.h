//
// StatusReport.h
// AES67 Linux audio
//
// How the service is doing, for the two that ask: a program, in JSON, and
// whoever reads the journal, in a line for each thing that changed.
//
#pragma once

#include "Service.h"

#include <map>
#include <string>
#include <vector>

namespace AES67::LinuxAudio {

std::string statusJson(const ServiceStatus& status);

class StatusLog {
public:
    /// The lines to write: one for each part whose state or whose error is not
    /// what it was the last time.
    std::vector<std::string> changes(const ServiceStatus& status);

private:
    std::map<std::string, std::string> last_;
};

}  // namespace AES67::LinuxAudio
