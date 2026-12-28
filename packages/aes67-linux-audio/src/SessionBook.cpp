#include "SessionBook.h"

namespace AES67::LinuxAudio {

void SessionBook::tick(Clock::time_point now) {
    if (!listening_ && now >= nextTry_) {
        nextTry_ = now + kRetryEvery;
        listening_ = listener_.initialize(interfaceIP_) && listener_.start();
        error_ = listening_ ? "" : "cannot listen for announcements (SAP) on " + interfaceIP_;
    }
    read(listener_.getDiscoveredStreams());
}

void SessionBook::reopen() {
    listener_.stop();
    listening_ = false;
    nextTry_ = {};
}

std::string SessionBook::whyMissing(const std::string& name) const {
    if (!error_.empty()) return error_;
    if (const auto why = reader_.whyRefused(name)) return "\"" + name + "\" " + *why;
    return "no session \"" + name + "\" announced yet";
}

}  // namespace AES67::LinuxAudio
