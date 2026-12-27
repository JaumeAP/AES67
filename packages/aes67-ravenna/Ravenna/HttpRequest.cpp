//
// HttpRequest.cpp
// AES67 RAVENNA session layer
//

#include "Ravenna/HttpRequest.h"

#include "Ravenna/ApiReplies.h"

#include <sys/socket.h>

#include <algorithm>
#include <limits>

namespace AES67::Ravenna {

size_t endOfHeaders(const std::string& text) {
    for (size_t end = text.find('\n'); end != std::string::npos; end = text.find('\n', end + 1)) {
        if (text.compare(end + 1, 1, "\n") == 0) return end + 2;
        if (text.compare(end + 1, 2, "\r\n") == 0) return end + 3;
    }
    return std::string::npos;
}

std::optional<std::string> headerValue(const std::string& text, const std::string& name) {
    const std::string wanted = lowered(name);
    const size_t end = std::min(endOfHeaders(text), text.size());
    size_t lineStart = text.find('\n');
    while (lineStart != std::string::npos && ++lineStart < end) {
        const size_t lineEnd = text.find('\n', lineStart);
        const std::string line = text.substr(lineStart, std::min(lineEnd, end) - lineStart);
        const size_t colon = line.find(':');
        if (colon != std::string::npos && lowered(trimmed(line.substr(0, colon))) == wanted) {
            return trimmed(line.substr(colon + 1));
        }
        lineStart = lineEnd;
    }
    return std::nullopt;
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

        request.bodyAt = endOfHeaders(text);
        if (request.bodyAt == std::string::npos) {
            if (text.size() >= most) return refused(413);
            continue;
        }
        const std::optional<size_t> length =
            digitsOnly(headerValue(text, "Content-Length").value_or("0"));
        if (!length) return refused(400);
        if (request.bodyAt > most || *length > most - request.bodyAt) return refused(413);
        if (text.size() - request.bodyAt >= *length) return request;
    }
}

void finishSending(int fd, SocketDeadline deadline) {
    ::shutdown(fd, SHUT_WR);
    char buffer[4096];
    while (receiveBefore(deadline, fd, buffer, sizeof(buffer)) > 0) {
    }
}

} // namespace AES67::Ravenna
