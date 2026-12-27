//
// SessionBook.h
// AES67 Linux audio
//
// The sessions heard over SAP (RFC 2974), read. SAPListener keeps the text of
// each and gives it on asking; reading all of it again four times a second for
// every receiver would be work for nothing, so what was read is kept by its
// text.
//
#pragma once

#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/SAPListener.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace AES67::LinuxAudio {

class SessionBook {
public:
    /// Listens on the interface with this address. False when it cannot.
    bool open(const std::string& interfaceIP);

    /// Reads what is new since the last time.
    void tick();

    const std::vector<SDPSession>& sessions() const { return sessions_; }

private:
    SAPListener listener_;
    std::map<std::string, std::optional<SDPSession>> read_;
    std::vector<SDPSession> sessions_;
};

}  // namespace AES67::LinuxAudio
