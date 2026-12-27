//
// HttpRequest.cpp
// AES67 RAVENNA session layer
//

#include "Ravenna/HttpRequest.h"

#include "Ravenna/ApiReplies.h"

#include <sys/socket.h>

#include <algorithm>
#include <charconv>
#include <limits>
#include <system_error>
#include <utility>
#include <vector>

namespace AES67::Ravenna {
namespace {

/// How long a client may say nothing while finishSending() waits for it: what
/// it had on its way is there by then, and a server's only thread waits too.
constexpr int kFinishSilenceMs = 200;

/// What every line of that header says, in their order.
std::vector<std::string> headerValues(const std::string& text, const std::string& name) {
    std::vector<std::string> values;
    const std::string wanted = lowered(name);
    const size_t end = std::min(endOfHeaders(text), text.size());
    size_t lineStart = text.find('\n');
    while (lineStart != std::string::npos && ++lineStart < end) {
        const size_t lineEnd = text.find('\n', lineStart);
        const std::string line = text.substr(lineStart, std::min(lineEnd, end) - lineStart);
        const size_t colon = line.find(':');
        if (colon != std::string::npos && lowered(trimmed(line.substr(0, colon))) == wanted) {
            values.push_back(trimmed(line.substr(colon + 1)));
        }
        lineStart = lineEnd;
    }
    return values;
}

/// The size a chunk's first line gives, or nothing when it gives none or one
/// over `most`. What follows a semicolon is an extension, which nothing here
/// knows and a recipient must ignore (RFC 9112 sec 7.1.1).
std::optional<size_t> chunkSize(const std::string& line, size_t most) {
    if (line.empty() || line.back() != '\r') return std::nullopt;
    const char* const last = line.data() + line.size() - 1;
    size_t size = 0;
    const auto [end, failure] = std::from_chars(line.data(), last, size, 16);
    if (failure != std::errc{} || size > most) return std::nullopt;
    const std::string rest = trimmed(std::string(end, last));
    if (!rest.empty() && rest.front() != ';') return std::nullopt;
    return size;
}

} // namespace

BodyFraming bodyFraming(const std::string& text) {
    using Kind = BodyFraming::Kind;
    std::vector<std::string> codings = headerValues(text, "Transfer-Encoding");
    codings.erase(std::remove_if(codings.begin(), codings.end(),
                                 [](const std::string& one) { return lowered(one) == "identity"; }),
                  codings.end());
    const std::vector<std::string> stated = headerValues(text, "Content-Length");
    if (!codings.empty()) {
        if (!stated.empty()) return {Kind::Malformed, 0, {}};
        const bool isChunked = codings.size() == 1 && lowered(codings.front()) == "chunked";
        return {isChunked ? Kind::Chunked : Kind::Coded, 0, codings.front()};
    }
    if (stated.empty()) return {};
    const std::optional<size_t> length = digitsOnly(stated.front());
    const bool isOne = std::all_of(stated.begin(), stated.end(), [&](const std::string& other) {
        return digitsOnly(other) == length;
    });
    if (!length || !isOne) return {Kind::Malformed, 0, {}};
    return {Kind::Length, *length, {}};
}

ChunkedBody decodeChunked(const std::string& coded, size_t most) {
    using State = ChunkedBody::State;
    std::string body;
    size_t at = 0;
    while (true) {
        const size_t lineEnd = coded.find('\n', at);
        if (lineEnd == std::string::npos) return {State::NotWhole, {}};
        const auto size = chunkSize(coded.substr(at, lineEnd - at), most - body.size());
        if (!size) return {State::Malformed, {}};
        at = lineEnd + 1;
        if (*size == 0) break;
        if (coded.size() - at < *size + 2) return {State::NotWhole, {}};
        if (coded.compare(at + *size, 2, "\r\n") != 0) return {State::Malformed, {}};
        body.append(coded, at, *size);
        at += *size + 2;
    }
    // The trailers, up to an empty line.
    while (true) {
        const size_t lineEnd = coded.find('\n', at);
        if (lineEnd == std::string::npos) return {State::NotWhole, {}};
        if (lineEnd == at || coded[lineEnd - 1] != '\r') return {State::Malformed, {}};
        if (lineEnd == at + 1) return {State::Whole, std::move(body)};
        at = lineEnd + 1;
    }
}

size_t endOfHeaders(const std::string& text) {
    for (size_t end = text.find('\n'); end != std::string::npos; end = text.find('\n', end + 1)) {
        if (text.compare(end + 1, 1, "\n") == 0) return end + 2;
        if (text.compare(end + 1, 2, "\r\n") == 0) return end + 3;
    }
    return std::string::npos;
}

std::optional<std::string> headerValue(const std::string& text, const std::string& name) {
    const std::vector<std::string> values = headerValues(text, name);
    if (values.empty()) return std::nullopt;
    return values.front();
}

std::optional<size_t> digitsOnly(const std::string& text) {
    if (text.empty()) return std::nullopt;
    constexpr size_t kLargest = std::numeric_limits<size_t>::max();
    size_t value = 0;
    for (const char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        const size_t digit = static_cast<size_t>(c - '0');
        value = value > (kLargest - digit) / 10 ? kLargest : value * 10 + digit;
    }
    return value;
}

ReceivedRequest receiveRequest(int fd, SocketDeadline deadline, int silenceMs, size_t most) {
    ReceivedRequest request;
    std::string& text = request.text;
    const auto refused = [&request](int status) {
        request.refusal = status;
        return request;
    };

    while (true) {
        char buffer[4096];
        const ssize_t received = receiveBefore(std::min(deadline, deadlineAfter(silenceMs)), fd,
                                               buffer, sizeof(buffer));
        if (received <= 0) return refused(408);
        text.append(buffer, static_cast<size_t>(received));

        const size_t bodyAt = endOfHeaders(text);
        if (bodyAt == std::string::npos) {
            if (text.size() >= most) return refused(413);
            continue;
        }
        const BodyFraming body = bodyFraming(text);
        if (body.kind == BodyFraming::Kind::Malformed) return refused(400);
        if (body.kind == BodyFraming::Kind::Chunked || body.kind == BodyFraming::Kind::Coded) {
            return refused(501);
        }
        if (bodyAt > most || body.length > most - bodyAt) return refused(413);
        if (text.size() - bodyAt >= body.length) {
            text.resize(bodyAt + body.length);
            return request;
        }
    }
}

void finishSending(int fd, SocketDeadline deadline) {
    ::shutdown(fd, SHUT_WR);
    char buffer[4096];
    while (receiveBefore(std::min(deadline, deadlineAfter(kFinishSilenceMs)), fd, buffer,
                         sizeof(buffer)) > 0) {
    }
}

} // namespace AES67::Ravenna
