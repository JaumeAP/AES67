//
// HttpRequest.cpp
// AES67 RAVENNA session layer
//

#include "Ravenna/HttpRequest.h"

#include "Ravenna/ApiReplies.h"

#include <sys/socket.h>

#include <algorithm>
#include <limits>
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

} // namespace

BodyFraming bodyFraming(const std::string& text) {
    if (headerValue(text, "Transfer-Encoding")) return {BodyFraming::Kind::Coded, 0};
    const std::vector<std::string> stated = headerValues(text, "Content-Length");
    if (stated.empty()) return {BodyFraming::Kind::NotStated, 0};
    const std::optional<size_t> length = digitsOnly(stated.front());
    const bool isOne = std::all_of(stated.begin(), stated.end(), [&](const std::string& other) {
        return digitsOnly(other) == length;
    });
    if (!length || !isOne) return {BodyFraming::Kind::Malformed, 0};
    return {BodyFraming::Kind::Length, *length};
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
        if (body.kind == BodyFraming::Kind::Coded) return refused(501);
        if (body.kind == BodyFraming::Kind::Malformed) return refused(400);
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
