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
#include <optional>
#include <sstream>
#include <string_view>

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

/// An answer whose headers are there. What they say is read once, and its body
/// as far as it has come, so that a piece costs no more for those before it.
class Answer {
public:
    explicit Answer(const std::string& raw)
        : status_(statusOf(raw)),
          begins_(Ravenna::endOfHeaders(raw)),
          framing_(Ravenna::bodyFraming(raw)) {}

    /// Takes what has come since the last time.
    void read(const std::string& raw) {
        // Whatever their headers say (RFC 9112 sec 6.3).
        if (status_ == 204 || status_ == 304) {
            isWhole = true;
            return;
        }
        const size_t come = raw.size() - begins_;
        switch (framing_.kind) {
            case Framing::NotStated:
                break;
            case Framing::Length:
                if (framing_.length > HTTPClient::kMaxBodyBytes) {
                    refuse("the answer declares a body this will not read: " +
                           std::to_string(framing_.length) + " bytes");
                } else if (come >= framing_.length) {
                    isWhole = true;
                    body = raw.substr(begins_, framing_.length);
                }
                break;
            case Framing::Chunked:
                Ravenna::continueChunked(std::string_view(raw).substr(begins_),
                                         HTTPClient::kMaxBodyBytes, chunks_);
                if (chunks_.state == Ravenna::ChunkedBody::State::Whole) {
                    isWhole = true;
                    body = std::move(chunks_.body);
                } else if (chunks_.state == Ravenna::ChunkedBody::State::Malformed) {
                    refuse("the answer is in chunks that are malformed or too long");
                }
                break;
            case Framing::Coded:
                refuse("the answer is in a transfer coding this will not read: " +
                       framing_.coding);
                break;
            case Framing::Malformed:
                refuse("the answer does not say in one way how long its body is");
                break;
        }
    }

    /// Takes the body of an answer that ends with its connection.
    void end(const std::string& raw) { body = raw.substr(begins_); }

    int status() const { return status_; }
    bool isLengthStated() const { return framing_.kind != Framing::NotStated; }

    bool isWhole{false};  ///< Nothing more of it is wanted.
    std::string body;     ///< When it is whole, or after end().
    std::string error;    ///< Why it will not be read, or nothing when it will.

private:
    void refuse(std::string why) {
        isWhole = true;
        error = std::move(why);
    }

    int status_;
    size_t begins_;
    Ravenna::BodyFraming framing_;
    Ravenna::ChunkedBody chunks_;
};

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
    std::optional<Answer> answer;
    int failure = 0;
    while (!(answer && answer->isWhole) && raw.size() <= kMostToRead) {
        const ssize_t n = receiveBefore(deadline, fd, chunk, sizeof(chunk));
        if (n < 0) failure = errno;
        if (n <= 0) break;
        raw.append(chunk, static_cast<size_t>(n));
        if (!answer) {
            dropInterim(raw);
            if (Ravenna::endOfHeaders(raw) == std::string::npos) continue;
            answer.emplace(raw);
        }
        answer->read(raw);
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

    if (!answer) {
        response.error = "malformed answer from " + host_;
        return response;
    }
    if (!answer->isWhole && !answer->isLengthStated()) answer->end(raw);

    if (answer->status() == 0) {
        response.error = "malformed status line from " + host_;
    } else if (!answer->error.empty()) {
        response.error = answer->error;
    } else if (answer->body.size() > kMaxBodyBytes) {
        response.error = "body larger than " + std::to_string(kMaxBodyBytes) + " bytes";
    } else if (!answer->isWhole && raw.size() > kMostToRead) {
        // Not the body: the sizes of its chunks count here too.
        response.error = "the answer from " + host_ + " is longer than " +
                         std::to_string(kMostToRead) + " bytes";
    } else if (!answer->isWhole && answer->isLengthStated()) {
        // Closed before the end (RFC 9112 sec 8): part of a description can
        // still read as one.
        response.error = "the answer from " + host_ + " broke off";
    } else {
        response.status = answer->status();
        response.body = std::move(answer->body);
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
