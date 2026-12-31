//
// RTSPClient.cpp
// AES67 macOS Driver - Build #16
// RTSP client implementation for stream control
// RFC 2326 - Real Time Streaming Protocol
//

#include "RTSPClient.h"
#include "NetworkEngine/Discovery/URLAuthority.h"
#include "Ravenna/HTTPClient.h"  // toLower
#include <unistd.h>
#include <iostream>
#include <sstream>

namespace AES67 {

namespace RtspCodec = Ravenna::RtspCodec;

namespace {
const std::string kScheme = "rtsp://";
} // namespace


//
// Constructor
//
RTSPClient::RTSPClient(const std::string& url)
    : url_(url)
{
    // host_ is the name as it was written, which is what the resolver wants. A
    // refusal leaves it empty, and connect() stops.
    std::string path;  // each request is given its own
    if (parseURL(url_, host_, port_, path)) {
        // Lower case is how a scheme is written, whatever case it is read in
        // (RFC 3986 sec 3.1), and this one goes out on a request line.
        url_.replace(0, kScheme.size(), kScheme);
    }
    // "/by-name/<node> <name>" is how these URLs are written by hand and by the
    // daemon's convention, and a request line cannot carry the space. Nor can
    // it carry a host's bytes above 0x7F (RFC 3986 sec 3.2.2). What is already
    // encoded stays as it is.
    url_ = RtspCodec::encodeURL(url_);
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
    const std::map<std::string, std::string>& headers)
{
    if (socket_ < 0) {
        return std::nullopt;
    }

    // Use full URL for DESCRIBE, path for others
    const std::string uri = method == "DESCRIBE" ? url_ : RtspCodec::encodeURL(path);
    const std::string requestStr =
        RtspCodec::buildRequest(method, uri, cseq_++, userAgent_, headers);

    // Send request
    if (!sendBefore(deadline_, socket_, requestStr.data(), requestStr.size())) {
        std::cerr << "RTSPClient: Failed to send request" << '\n';
        return std::nullopt;
    }

    // Read response
    auto responseStr = readResponse();
    if (!responseStr) {
        return std::nullopt;
    }

    // Parse response
    auto response = RtspCodec::parseResponse(*responseStr);
    if (response) {
        lastResponse_ = *response;
    }

    return response;
}

//
// Parse URL
//
bool RTSPClient::parseURL(const std::string& url, std::string& host, uint16_t& port, std::string& path) {
    // Expected format: rtsp://host:port/path or rtsp://host/path

    // The scheme, in any case (RFC 3986 sec 3.1)
    if (toLower(url.substr(0, kScheme.size())) != kScheme) return false;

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
        deadline_ = deadlineAfter(timeoutMs_);
        return true;  // Already connected
    }
    if (host_.empty()) {
        std::cerr << "RTSPClient: Not a URL this can use: " << url_ << '\n';
        return false;
    }

    std::string error;
    socket_ = connectTo(host_, port_, timeoutMs_, deadline_, error);
    if (socket_ < 0) {
        std::cerr << "RTSPClient: " << error << '\n';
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

    // Read to the end of the headers, and then as much of a body as they state
    size_t wholeSize = std::string::npos;  // until the headers have ended
    while (response.size() < wholeSize) {
        const ssize_t bytesRead = receiveBefore(deadline_, socket_, buffer, sizeof(buffer));
        if (bytesRead <= 0) {
            return std::nullopt;  // part of a description can read as one
        }
        response.append(buffer, static_cast<size_t>(bytesRead));
        if (wholeSize == std::string::npos) {
            const RtspCodec::Expected expected = RtspCodec::expected(response);
            if (expected.refused) return std::nullopt;
            wholeSize = expected.size;
        }
    }

    // What came after that is not the answer's: one that states no length has no
    // body (RFC 2326 sec 12.14), whatever arrived with its head.
    response.resize(wholeSize);
    return response;
}

} // namespace AES67
