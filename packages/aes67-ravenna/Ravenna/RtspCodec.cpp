//
// RtspCodec.cpp
// AES67 RAVENNA session layer
// The messages of an RTSP client (RFC 2326)
//
#include "Ravenna/RtspCodec.h"

#include "Ravenna/ApiReplies.h"
#include "Ravenna/HttpRequest.h"

#include <cstdio>
#include <sstream>

namespace AES67::Ravenna {

bool RTSPResponse::HeaderNameLess::operator()(const std::string& a, const std::string& b) const {
    return lowered(a) < lowered(b);
}

namespace RtspCodec {

namespace {
// Bounded because the length arrives from an unauthenticated server: an SDP
// answer is bytes, not megabytes.
constexpr size_t kMaxRTSPBodyBytes = 1 << 20; // 1 MiB

bool isReadable(const BodyFraming& framing) {
    using Kind = BodyFraming::Kind;
    return framing.kind == Kind::NotStated ||
           (framing.kind == Kind::Length && framing.length <= kMaxRTSPBodyBytes);
}
} // namespace

// The escaping a DESCRIBE/SETUP/PLAY/PAUSE/TEARDOWN request line applies to
// what it sends. A URL cannot carry a raw space -- an unescaped one splits
// the request line into extra fields, which a server answers with 400 Bad
// Request rather than the resource that was asked for -- and by-name paths
// carry one by convention: bondagit/aes67-linux-daemon's own RTSP server
// serves "/by-name/<node id> <name>", a space and all. Mirrors
// cpp-httplib's encode_url, which that daemon's own RTSP client applies
// before sending: space, '+', CR, LF, apostrophe, comma and semicolon are
// escaped, along with any byte >= 0x80; '/' and ':' are left alone, which is
// what makes it safe to run over the whole "rtsp://host:port/path" rather
// than just the path component. Beyond that list, every other control
// character is escaped as well: RFC 3986 allows none in a URL.
std::string encodeURL(const std::string& url) {
    std::string result;
    result.reserve(url.size());
    for (unsigned char c : url) {
        switch (c) {
            case '+': result += "%2B"; break;
            case '\'': result += "%27"; break;
            case ',': result += "%2C"; break;
            case ';': result += "%3B"; break;
            default:
                if (c <= 0x20 || c >= 0x7F) {
                    char hex[4];
                    const int written = std::snprintf(hex, sizeof(hex), "%02X", c);
                    (void)written;  // always 2 for a single byte
                    result += '%';
                    result += hex;
                } else {
                    result += static_cast<char>(c);
                }
        }
    }
    return result;
}

std::string buildRequest(const std::string& method,
                         const std::string& uri,
                         int cseq,
                         const std::string& userAgent,
                         const std::map<std::string, std::string>& headers)
{
    std::ostringstream request;
    request << method << " " << uri << " RTSP/1.0\r\n";
    request << "CSeq: " << cseq << "\r\n";
    request << "User-Agent: " << userAgent << "\r\n";

    // Add custom headers
    for (const auto& [key, value] : headers) {
        request << key << ": " << value << "\r\n";
    }

    request << "\r\n";

    return request.str();
}

Expected expected(const std::string& text) {
    const size_t bodyAt = endOfHeaders(text);
    if (bodyAt == std::string::npos) return {};
    const BodyFraming framing = bodyFraming(text);
    if (!isReadable(framing)) return {true};
    return {false, bodyAt + framing.length};
}

std::optional<RTSPResponse> parseResponse(const std::string& responseStr) {
    RTSPResponse response;

    std::istringstream stream(responseStr);
    std::string line;

    // Parse status line: RTSP/1.0 200 OK
    if (!std::getline(stream, line)) {
        return std::nullopt;
    }

    // Remove \r if present
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }

    std::istringstream statusLine(line);
    std::string protocol;
    statusLine >> protocol >> response.statusCode;
    std::getline(statusLine, response.statusMessage);

    // Trim leading space from message
    if (!response.statusMessage.empty() && response.statusMessage[0] == ' ') {
        response.statusMessage = response.statusMessage.substr(1);
    }

    // Parse headers
    while (std::getline(stream, line) && line != "\r" && !line.empty()) {
        // Remove \r if present. The loop condition already stopped on an
        // empty line, so there is a back() to look at.
        if (line.back() == '\r') {
            line.pop_back();
        }

        size_t colon = line.find(':');
        if (colon != std::string::npos) {
            const std::string value = line.substr(colon + 1);
            // A value of nothing but blanks is kept as it came.
            const std::string bare = trimmed(value);
            response.headers[line.substr(0, colon)] = bare.empty() ? value : bare;
        }
    }

    // The body: as long as it says, or all there is
    const BodyFraming framing = bodyFraming(responseStr);
    if (!isReadable(framing)) return std::nullopt;
    const size_t bodyAt = endOfHeaders(responseStr);
    if (bodyAt != std::string::npos) {
        response.body = framing.kind == BodyFraming::Kind::Length
                            ? responseStr.substr(bodyAt, framing.length)
                            : responseStr.substr(bodyAt);
    }

    return response;
}

} // namespace RtspCodec

} // namespace AES67::Ravenna
