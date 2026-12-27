//
// HTTPClient.cpp
// AES67 RAVENNA session layer
//

#include "Ravenna/HTTPClient.h"

#include "Ravenna/HttpRequest.h"
#include "Ravenna/SocketDeadline.h"

#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <sstream>

namespace AES67 {

std::string toLower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char letter) { return static_cast<char>(std::tolower(letter)); });
    return text;
}

namespace {

using Framing = Ravenna::BodyFraming::Kind;

/// Why the body of an answer will not be read, or nothing when it will.
std::string refusalOf(const std::string& raw, const Ravenna::BodyFraming& framing) {
    if (framing.kind == Framing::Coded) {
        return "the answer is in a transfer coding this will not read: " +
               *Ravenna::headerValue(raw, "Transfer-Encoding");
    }
    if (framing.kind == Framing::Malformed || framing.length > HTTPClient::kMaxBodyBytes) {
        return "the answer declares a body this will not read: " +
               *Ravenna::headerValue(raw, "Content-Length");
    }
    return {};
}

/// How much of an answer to read, head and body, as far as it says so itself.
size_t statedLength(const std::string& raw) {
    const size_t bodyAt = Ravenna::endOfHeaders(raw);
    if (bodyAt == std::string::npos) return std::string::npos;
    const Ravenna::BodyFraming framing = Ravenna::bodyFraming(raw);
    if (!refusalOf(raw, framing).empty()) return bodyAt;
    return framing.kind == Framing::Length ? bodyAt + framing.length : std::string::npos;
}

} // namespace

HTTPClient::HTTPClient(std::string host, uint16_t port, int timeoutMs)
    : host_(std::move(host)), port_(port), timeoutMs_(timeoutMs) {}

HTTPResponse HTTPClient::perform(const std::string& method,
                                 const std::string& path,
                                 const std::string& body,
                                 const std::string& contentType) {
    HTTPResponse response;

    SocketDeadline deadline;
    const int fd = connectTo(host_, port_, timeoutMs_, deadline, response.error);
    if (fd < 0) return response;

    // 1.0, because a server must not answer that in a transfer coding (RFC 9112
    // sec 6.1), and nothing else of 1.1 is wanted on a connection for one
    // request.
    std::ostringstream request;
    request << method << " " << path << " HTTP/1.0\r\n"
            << "Host: " << host_ << ":" << port_ << "\r\n"
            << "User-Agent: AES67macOSDriver\r\n";
    if (!accept_.empty()) request << "Accept: " << accept_ << "\r\n";
    if (!contentType.empty()) request << "Content-Type: " << contentType << "\r\n";
    request << "Content-Length: " << body.size() << "\r\n"
            << "Connection: close\r\n\r\n"
            << body;
    const std::string requestText = request.str();

    if (!sendBefore(deadline, fd, requestText.data(), requestText.size())) {
        ::close(fd);
        response.error = "cannot send the request to " + host_;
        return response;
    }

    // Read until it is all there or the server closes, bounded in size and in
    // time: a server that keeps talking is cut off rather than followed.
    std::string raw;
    char chunk[4096];
    size_t whole = std::string::npos;
    int failure = 0;
    while (raw.size() < whole && raw.size() <= kMaxBodyBytes + 8192) {
        const ssize_t n = receiveBefore(deadline, fd, chunk, sizeof(chunk));
        if (n < 0) failure = errno;
        if (n <= 0) break;
        raw.append(chunk, static_cast<size_t>(n));
        if (whole == std::string::npos) whole = statedLength(raw);
    }
    ::close(fd);

    if (raw.empty()) {
        response.error = "no answer from " + host_;
        return response;
    }
    if (failure != 0) {
        response.error = "the answer from " + host_ +
                         (failure == ETIMEDOUT
                              ? " was not over within " + std::to_string(timeoutMs_) + " ms"
                              : " broke off");
        return response;
    }

    const size_t bodyAt = Ravenna::endOfHeaders(raw);
    if (bodyAt == std::string::npos) {
        response.error = "malformed answer from " + host_;
        return response;
    }
    response.body = raw.substr(bodyAt);

    // "HTTP/1.1 200 OK", where the words after the number may be missing.
    std::istringstream statusLine(raw.substr(0, raw.find('\n')));
    std::string version;
    std::string statusText;
    statusLine >> version >> statusText;
    const auto status = Ravenna::digitsOnly(statusText);
    if (!status || *status < 100 || *status > 599) {
        response.error = "malformed status line from " + host_;
        return response;
    }
    response.status = static_cast<int>(*status);

    const Ravenna::BodyFraming framing = Ravenna::bodyFraming(raw);
    response.error = refusalOf(raw, framing);
    if (!response.error.empty()) {
        response.status = 0;
        return response;
    }
    if (framing.kind == Framing::Length) {
        if (response.body.size() < framing.length) {
            // Closed before the end (RFC 9112 sec 8): part of a description can
            // still read as one.
            response.status = 0;
            response.error = "the answer from " + host_ + " broke off";
            return response;
        }
        response.body.resize(framing.length);
    }

    if (response.body.size() > kMaxBodyBytes) {
        response.status = 0;
        response.error = "body larger than " + std::to_string(kMaxBodyBytes) + " bytes";
        return response;
    }

    return response;
}

HTTPResponse HTTPClient::get(const std::string& path, const std::string& accept) {
    accept_ = accept;
    HTTPResponse response = perform("GET", path);
    accept_.clear();
    return response;
}

HTTPResponse HTTPClient::post(const std::string& path, const std::string& body,
                              const std::string& contentType) {
    return perform("POST", path, body, contentType);
}

HTTPResponse HTTPClient::del(const std::string& path) {
    return perform("DELETE", path);
}

} // namespace AES67
