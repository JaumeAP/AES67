//
// RefusalLog.h
// Which refused descriptions are still worth a line in the log.
//
// A session is announced again every few seconds for as long as it lasts, and
// anybody on the network can announce one. Logging every refusal would fill
// the disk at the pace of whoever is sending, so each description is logged
// once, and only so many of them.
//

#pragma once

#include <cstddef>
#include <functional>
#include <mutex>
#include <set>
#include <string>

namespace AES67 {

class RefusalLog {
public:
    static constexpr size_t kMaxDescriptions = 64;

    enum class Answer { Log, LogAndSayItIsTheLast, Skip };

    Answer next(const std::string& description) {
        const size_t key = std::hash<std::string>{}(description);
        const std::lock_guard<std::mutex> lock(mutex_);
        if (seen_.size() >= kMaxDescriptions || !seen_.insert(key).second) return Answer::Skip;
        return seen_.size() == kMaxDescriptions ? Answer::LogAndSayItIsTheLast : Answer::Log;
    }

private:
    std::mutex mutex_;
    std::set<size_t> seen_;
};

} // namespace AES67
