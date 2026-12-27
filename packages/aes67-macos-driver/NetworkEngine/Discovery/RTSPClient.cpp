//
// RTSPClient.cpp
// AES67 macOS Driver - Build #16
// RTSP client implementation for stream control
// RFC 2326 - Real Time Streaming Protocol
//

#include "RTSPClient.h"
#include "NetworkEngine/Discovery/URLAuthority.h"
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>
#include <iostream>

namespace AES67 {

namespace {
// Parse an RTSP Content-Length value defensively: the header arrives from
// an unauthenticated server, std::stoul throws on garbage, and this code
// runs inside coreaudiod where an uncaught exception is std::terminate for
// the whole audio daemon (2026-08-31 audit). Bounded because the value
// also drives a body resize(): an SDP answer is bytes, not megabytes.
constexpr size_t kMaxRTSPBodyBytes = 1 << 20; // 1 MiB

const std::string kScheme = "rtsp://";

bool parseContentLength(const std::string& text, size_t& out) {
    errno = 0;
    char* end = nullptr;
    unsigned long value = std::strtoul(text.c_str(), &end, 10);
    if (end == text.c_str() || errno == ERANGE) return false;
    if (value > kMaxRTSPBodyBytes) return false;
    out = static_cast<size_t>(value);
    return true;
}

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
// than just the path component.
std::string encodeRequestURL(const std::string& text) {
    std::string result;
    result.reserve(text.size());
    for (unsigned char c : text) {
        switch (c) {
            case ' ': result += "%20"; break;
            case '+': result += "%2B"; break;
            case '\r': result += "%0D"; break;
            case '\n': result += "%0A"; break;
            case '\'': result += "%27"; break;
            case ',': result += "%2C"; break;
            case ';': result += "%3B"; break;
            default:
                if (c >= 0x80) {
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
} // namespace


//
// Constructor
//
RTSPClient::RTSPClient(const std::string& url)
    : url_(url)
{
    // The path encoded first: "/by-name/<node> <name>" is how these URLs are
    // written by hand and by the daemon's convention, and a request line cannot
    // carry the space. Not the host yet: the resolver wants the name as it was
    // written. A refusal leaves host_ empty, and connect() stops.
    const size_t authority = url.find("://");
    const size_t pathStart =
        authority == std::string::npos ? std::string::npos : url.find('/', authority + 3);
    if (pathStart != std::string::npos) {
        url_ = url.substr(0, pathStart) + encodeRequestURL(url.substr(pathStart));
    }
    std::string path;  // each request is given its own
    if (parseURL(url_, host_, port_, path)) {
        // Lower case is how a scheme is written, whatever case it is read in
        // (RFC 3986 sec 3.1), and this one goes out on a request line.
        url_.replace(0, kScheme.size(), kScheme);
    }
    // Now the host too, for that same line: a URL has no byte above 0x7F in it
    // (RFC 3986 sec 3.2.2). What is already encoded stays as it is.
    url_ = encodeRequestURL(url_);
}

//
// Destructor
//
RTSPClient::~RTSPClient() {
    disconnect();
}

//
// DESCRIBE: Get SDP description
//
std::optional<SDPSession> RTSPClient::describe(const std::string& path) {
    if (!connect()) {
        return std::nullopt;
    }

    std::map<std::string, std::string> headers;
    headers["Accept"] = "application/sdp";

    auto response = sendRequest("DESCRIBE", path, headers);
    if (!response || !response->isSuccess()) {
        return std::nullopt;
    }

    // Parse SDP from body
    return SDPParser::parseString(response->body);
}

//
// SETUP: Setup stream transport
//
bool RTSPClient::setup(const std::string& path, uint16_t clientPort) {
    if (!connect()) {
        return false;
    }

    std::map<std::string, std::string> headers;
    std::ostringstream transport;
    transport << "RTP/AVP;unicast;client_port=" << clientPort << "-" << (clientPort + 1);
    headers["Transport"] = transport.str();

    auto response = sendRequest("SETUP", path, headers);
    if (!response || !response->isSuccess()) {
        return false;
    }

    // Extract session ID from response
    auto sessionIt = response->headers.find("Session");
    if (sessionIt != response->headers.end()) {
        sessionID_ = sessionIt->second;
        // Remove timeout parameter if present
        size_t semicolon = sessionID_.find(';');
        if (semicolon != std::string::npos) {
            sessionID_.resize(semicolon);  // not substr: assigned to itself
        }
    }

    return true;
}

//
// PLAY: Start playback
//
bool RTSPClient::play(const std::string& path) {
    if (!connect() || sessionID_.empty()) {
        return false;
    }

    std::map<std::string, std::string> headers;
    headers["Session"] = sessionID_;
    headers["Range"] = "npt=0.000-";  // Play from beginning

    auto response = sendRequest("PLAY", path, headers);
    return response && response->isSuccess();
}

//
// PAUSE: Pause playback
//
bool RTSPClient::pause(const std::string& path) {
    if (!connect() || sessionID_.empty()) {
        return false;
    }

    std::map<std::string, std::string> headers;
    headers["Session"] = sessionID_;

    auto response = sendRequest("PAUSE", path, headers);
    return response && response->isSuccess();
}

//
// TEARDOWN: Tear down stream
//
bool RTSPClient::teardown(const std::string& path) {
    if (!connect() || sessionID_.empty()) {
        return false;
    }

    std::map<std::string, std::string> headers;
    headers["Session"] = sessionID_;

    auto response = sendRequest("TEARDOWN", path, headers);
    sessionID_.clear();

    return response && response->isSuccess();
}

//
// Send RTSP request
//
std::optional<RTSPResponse> RTSPClient::sendRequest(
    const std::string& method,
    const std::string& path,
    const std::map<std::string, std::string>& headers,
    const std::string& body)
{
    if (socket_ < 0) {
        return std::nullopt;
    }

    // Build request
    std::ostringstream request;
    request << method << " ";

    // Use full URL for DESCRIBE, path for others
    if (method == "DESCRIBE") {
        request << url_;
    } else {
        request << encodeRequestURL(path);
    }

    request << " RTSP/1.0\r\n";
    request << "CSeq: " << cseq_++ << "\r\n";
    request << "User-Agent: " << userAgent_ << "\r\n";

    // Add custom headers
    for (const auto& [key, value] : headers) {
        request << key << ": " << value << "\r\n";
    }

    // Add content length if body present
    if (!body.empty()) {
        request << "Content-Length: " << body.length() << "\r\n";
        request << "Content-Type: application/sdp\r\n";
    }

    request << "\r\n";

    // Add body
    if (!body.empty()) {
        request << body;
    }

    std::string requestStr = request.str();

    // Send request
    ssize_t sent = send(socket_, requestStr.c_str(), requestStr.length(), 0);
    if (sent < 0) {
        std::cerr << "RTSPClient: Failed to send request" << '\n';
        return std::nullopt;
    }

    // Read response
    auto responseStr = readResponse();
    if (!responseStr) {
        return std::nullopt;
    }

    // Parse response
    auto response = parseResponse(*responseStr);
    if (response) {
        lastResponse_ = *response;
    }

    return response;
}

//
// Parse RTSP response
//
std::optional<RTSPResponse> RTSPClient::parseResponse(const std::string& responseStr) {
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
            std::string key = line.substr(0, colon);
            std::string value = line.substr(colon + 1);

            // Trim leading/trailing whitespace from value
            size_t start = value.find_first_not_of(" \t");
            size_t end = value.find_last_not_of(" \t");
            if (start != std::string::npos) {
                value = value.substr(start, end - start + 1);
            }

            response.headers[key] = value;
        }
    }

    // Read body if Content-Length is present
    auto contentLengthIt = response.headers.find("Content-Length");
    if (contentLengthIt != response.headers.end()) {
        size_t contentLength = 0;
        if (!parseContentLength(contentLengthIt->second, contentLength)) {
            return response; // malformed or absurd Content-Length: no body
        }
        if (contentLength > 0) {
            response.body.resize(contentLength);
            stream.read(&response.body[0], static_cast<std::streamsize>(contentLength));
            // A server may declare more than it sends. Keep what arrived
            // rather than the zero bytes resize() left behind it.
            response.body.resize(static_cast<size_t>(stream.gcount()));
        }
    } else {
        // Read remaining as body
        std::string remaining((std::istreambuf_iterator<char>(stream)),
                             std::istreambuf_iterator<char>());
        response.body = remaining;
    }

    return response;
}

//
// Parse URL
//
bool RTSPClient::parseURL(const std::string& url, std::string& host, uint16_t& port, std::string& path) {
    // Expected format: rtsp://host:port/path or rtsp://host/path

    // The scheme, in any case (RFC 3986 sec 3.1)
    if (url.size() < kScheme.size() ||
        !std::equal(kScheme.begin(), kScheme.end(), url.begin(), [](char expected, char c) {
            return RTSPResponse::HeaderNameLess::lower(c) == static_cast<unsigned char>(expected);
        })) {
        return false;
    }

    // RFC 3986 has no blank and no control character anywhere in a URL. This
    // one goes into a request line, which a space cuts short and a CRLF ends.
    if (std::any_of(url.begin(), url.end(), [](char c) {
            const unsigned char byte = static_cast<unsigned char>(c);
            return byte <= 0x20 || byte == 0x7F;
        })) {
        return false;
    }

    size_t hostStart = kScheme.size();
    size_t pathStart = url.find('/', hostStart);

    std::string hostPort;
    std::string parsedPath = "/";
    if (pathStart != std::string::npos) {
        hostPort = url.substr(hostStart, pathStart - hostStart);
        parsedPath = url.substr(pathStart);
    } else {
        hostPort = url.substr(hostStart);
    }

    if (!splitAuthority(hostPort, 554, host, port)) return false;
    path = std::move(parsedPath);
    return true;
}

//
// Connect to server
//
bool RTSPClient::connect() {
    if (socket_ >= 0) {
        return true;  // Already connected
    }
    if (host_.empty()) {
        std::cerr << "RTSPClient: Not a URL this can use: " << url_ << '\n';
        return false;
    }

    // Resolve hostname.
    //
    // getaddrinfo rather than gethostbyname: the older call hands back a
    // structure whose layout is the resolver's own, and reading an address
    // out of its h_addr_list is a load off a pointer nothing promised was
    // aligned -- UBSan says so on this platform. It is also not thread-safe
    // and speaks only IPv4, and this runs inside coreaudiod.
    struct addrinfo hints {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* resolved = nullptr;
    if (::getaddrinfo(host_.c_str(), nullptr, &hints, &resolved) != 0 || resolved == nullptr) {
        std::cerr << "RTSPClient: Failed to resolve host " << host_ << '\n';
        return false;
    }

    sockaddr_in serverAddr{};
    std::memcpy(&serverAddr, resolved->ai_addr, sizeof(serverAddr));
    ::freeaddrinfo(resolved);
    serverAddr.sin_family = AF_INET;
    serverAddr.sin_port = htons(port_);

    // Create socket
    socket_ = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_ < 0) {
        std::cerr << "RTSPClient: Failed to create socket" << '\n';
        return false;
    }

    // Set timeout
    struct timeval timeout;
    timeout.tv_sec = timeoutMs_ / 1000;
    timeout.tv_usec = (timeoutMs_ % 1000) * 1000;
    setsockopt(socket_, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(socket_, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));

    // Connect

    if (::connect(socket_, reinterpret_cast<sockaddr*>(&serverAddr), sizeof(serverAddr)) < 0) {
        std::cerr << "RTSPClient: Failed to connect to " << host_ << ":" << port_ << '\n';
        close(socket_);
        socket_ = -1;
        return false;
    }

    std::cout << "RTSPClient: Connected to " << host_ << ":" << port_ << '\n';
    return true;
}

//
// Disconnect from server
//
void RTSPClient::disconnect() {
    if (socket_ >= 0) {
        close(socket_);
        socket_ = -1;
    }
    sessionID_.clear();
}

//
// Read response from socket
//
std::optional<std::string> RTSPClient::readResponse() {
    if (socket_ < 0) {
        return std::nullopt;
    }

    std::string response;
    char buffer[4096];
    ssize_t bytesRead;

    // Read until we get end of headers (\r\n\r\n)
    bool headersComplete = false;
    size_t contentLength = 0;

    while (!headersComplete) {
        bytesRead = recv(socket_, buffer, sizeof(buffer) - 1, 0);
        if (bytesRead <= 0) {
            return std::nullopt;
        }

        buffer[bytesRead] = '\0';
        response.append(buffer, bytesRead);

        // Check for end of headers
        size_t headerEnd = response.find("\r\n\r\n");
        if (headerEnd != std::string::npos) {
            headersComplete = true;

            // Extract Content-Length if present. Through parseResponse(), so
            // that the reader and the parser agree on what the header is
            // called: its name has no one spelling (RFC 2326 sec 4.2).
            const auto head = parseResponse(response.substr(0, headerEnd + 4));
            if (head) {
                const auto stated = head->headers.find("Content-Length");
                if (stated != head->headers.end() &&
                    !parseContentLength(stated->second, contentLength)) {
                    contentLength = 0; // malformed/absurd: read no body
                }
            }
        }
    }

    // Read body if Content-Length specified
    if (contentLength > 0) {
        size_t bodyStart = response.find("\r\n\r\n") + 4;
        size_t currentBodySize = response.size() - bodyStart;

        while (currentBodySize < contentLength) {
            bytesRead = recv(socket_, buffer, sizeof(buffer) - 1, 0);
            if (bytesRead <= 0) {
                break;
            }
            buffer[bytesRead] = '\0';
            response.append(buffer, bytesRead);
            currentBodySize += bytesRead;
        }
    }

    return response;
}

} // namespace AES67
