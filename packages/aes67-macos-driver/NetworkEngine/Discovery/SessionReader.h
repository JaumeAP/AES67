//
// SessionReader.h
// AES67 macOS Driver
//
// What is heard over SAP (RFC 2974), read: the one way from a SAPListener's
// list to a receive stream, here and on Linux. The listener keeps the text of
// each announcement and gives all of them on asking. Reading them again every
// time would be work for nothing, so what was read is kept by its text.
//
#pragma once

#include "Driver/SDPParser.h"
#include "NetworkEngine/Discovery/SAPListener.h"
#include "NetworkEngine/SinkFollow.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace AES67 {

class SessionReader {
public:
    /// Takes these for all that is announced now. An announcement counts only
    /// when it came from the host it names as its origin: any other could be
    /// anybody's, and is not among the sessions.
    void read(const std::vector<SAPAnnouncement>& heard);

    const std::vector<AnnouncedSession>& sessions() const { return sessions_; }

    /// Why a session of this name is announced and not among them, as the rest
    /// of a sentence, or nothing when none is.
    std::optional<std::string> whyRefused(const std::string& name) const;

private:
    /// What the parser made of a description.
    struct Reading {
        std::optional<SDPSession> session;
        std::string refusal;  ///< why there is none
    };
    std::map<std::string, Reading> read_;
    std::vector<AnnouncedSession> sessions_;

    /// Announced, and not taken.
    struct Refused {
        std::string name;
        std::string why;
    };
    std::vector<Refused> refused_;
};

} // namespace AES67
