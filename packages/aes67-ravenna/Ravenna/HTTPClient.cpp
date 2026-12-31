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

/// Of an answer in all, with its headers and the sizes of its chunks.
constexpr size_t kMostToRead = HTTPClient::kMaxBodyBytes + 8192;

/// The path as the request line can carry it: blanks, controls and bytes above
/// 0x7E percent-encoded, so that none of them ends the line or adds a field to
/// it. All the rest stays, what is already encoded included.
std::string escapedPath(const std::string& path) {
    constexpr char kHex[] = "0123456789ABCDEF";
    std::string escaped;
    escaped.reserve(path.size());
    for (const unsigned char c : path) {
        if (c > 0x20 && c < 0x7F) {
            escaped += static_cast<char>(c);
        } else {
            escaped += {'%', kHex[c >> 4], kHex[c & 0x0F]};
        }
    }
    return escaped;
}

/// The status of an answer, or 0 when its first line gives none: "HTTP/1.1 200
/// OK", where the words after the number may be missing.
int statusOf(const std::string& raw) {
    std::istringstream line(raw.substr(0, raw.find('\n')));
    std::string version;
    std::string text;
    line >> version >> text;
    const auto status = Ravenna::digitsOnly(text);
    return status && *status >= 100 && *status <= 599 ? static_cast<int>(*status) : 0;
}

/// The body of an answer whose headers are there, as far as it has come.
struct ReadBody {
    bool isWhole{false};  ///< Nothing more of it is wanted.
    std::string body;
    std::string error;    ///< Why it will not be read, or nothing when it will.
};

ReadBody readBody(const std::string& raw) {
    // Whatever their headers say (RFC 9112 sec 6.3).
    const int status = statusOf(raw);
    if (status == 204 || status == 304) return {true, {}, {}};

    const Ravenna::BodyFraming framing = Ravenna::bodyFraming(raw);
    std::string body = raw.substr(Ravenna::endOfHeaders(raw));
    switch (framing.kind) {
        case Framing::NotStated:
            break;
        case Framing::Length:
            if (framing.length > HTTPClient::kMaxBodyBytes) {
                return {true, {}, "the answer declares a body this will not read: " +
                                      std::to_string(framing.length) + " bytes"};
            }
            if (body.size() < framing.length) break;
            body.resize(framing.length);
            return {true, std::move(body), {}};
        case Framing::Chunked: {
            Ravenna::ChunkedBody chunks =
                Ravenna::decodeChunked(body, HTTPClient::kMaxBodyBytes);
            if (chunks.state == Ravenna::ChunkedBody::State::NotWhole) break;
            if (chunks.state == Ravenna::ChunkedBody::State::Whole) {
                return {true, std::move(chunks.body), {}};
            }
            return {true, {}, "the answer is in chunks that are malformed or too long"};
        }
        case Framing::Coded:
            return {true, {}, "the answer is in a transfer coding this will not read: " +
                                  framing.coding};
        case Framing::Malformed:
            return {true, {}, "the answer does not say in one way how long its body is"};
    }
    return {false, std::move(body), {}};
}

/// Takes off what comes before the answer itself: "100 Continue" and its like
/// are complete messages without a body (RFC 9110 sec 15.2).
void dropInterim(std::string& raw) {
    while (true) {
        const size_t end = Ravenna::endOfHeaders(raw);
        if (end == std::string::npos || statusOf(raw) / 100 != 1) return;
        raw.erase(0, end);
    }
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

    // Not 1.0, though a server must not answer that in chunks (RFC 9112 sec
    // 6.1): there are front ends that refuse it with 426.
    std::ostringstream request;
    request << method << " " << escapedPath(path) << " HTTP/1.1\r\n"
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
    ReadBody read;
    int failure = 0;
    while (!read.isWhole && raw.size() <= kMostToRead) {
        const ssize_t n = receiveBefore(deadline, fd, chunk, sizeof(chunk));
        if (n < 0) failure = errno;
        if (n <= 0) break;
        raw.append(chunk, static_cast<size_t>(n));
        dropInterim(raw);
        if (Ravenna::endOfHeaders(raw) != std::string::npos) read = readBody(raw);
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

    if (Ravenna::endOfHeaders(raw) == std::string::npos) {
        response.error = "malformed answer from " + host_;
    } else if (statusOf(raw) == 0) {
        response.error = "malformed status line from " + host_;
    } else if (!read.error.empty()) {
        response.error = read.error;
    } else if (!read.isWhole && (read.body.size() > kMaxBodyBytes || raw.size() > kMostToRead)) {
        response.error = "body larger than " + std::to_string(kMaxBodyBytes) + " bytes";
    } else if (!read.isWhole && Ravenna::bodyFraming(raw).kind != Framing::NotStated) {
        // Closed before the end (RFC 9112 sec 8): part of a description can
        // still read as one.
        response.error = "the answer from " + host_ + " broke off";
    } else {
        response.status = statusOf(raw);
        response.body = std::move(read.body);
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
