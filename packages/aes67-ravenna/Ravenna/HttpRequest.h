//
// HttpRequest.h
// AES67 RAVENNA session layer
//
// Reading an HTTP message: where its headers end, what one of them says, how
// long its body is. The client and both servers do it the same way, or one of
// them takes for the whole of a message what another takes for half of it.
//
#pragma once

#include "Ravenna/SocketDeadline.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace AES67::Ravenna {

/// Where the headers are over and the body begins: after the first empty line.
/// npos when it has not come yet. Any line may end in a bare line feed (RFC
/// 9112 sec 2.2).
size_t endOfHeaders(const std::string& text);

/// A number that is written with digits and nothing else, as a length is (RFC
/// 9110 sec 8.6). One too large for the type is the largest there is, which is
/// over any limit.
std::optional<size_t> digitsOnly(const std::string& text);

/// How the headers of a message say where its body ends (RFC 9112 sec 6.3).
struct BodyFraming {
    enum class Kind {
        NotStated,  ///< A request has no body then, and an answer ends with the connection.
        Length,     ///< `length` bytes.
        Chunked,    ///< As decodeChunked() reads it.
        Coded,      ///< Any other transfer coding, which nothing here reads.
        Malformed,  ///< A length that is no number, two that differ, or one beside a coding.
    };
    Kind kind{Kind::NotStated};
    size_t length{0};
    std::string coding;  ///< The names, all of them, in their order. `identity` is none.
};
BodyFraming bodyFraming(const std::string& text);

/// What the chunks of a body are together.
struct ChunkedBody {
    enum class State { NotWhole, Whole, Malformed };
    State state{State::NotWhole};
    std::string body;  ///< When it is whole.

    /// How far continueChunked() has come.
    size_t at{0};                  ///< The first byte not taken.
    std::optional<size_t> chunk;   ///< The size of the one at `at`, once read.
    bool inTrailers{false};
};

/// Goes on where it was, with all that has come since the first byte after the
/// headers, so that what was read is not read again. `body` holds the chunks
/// taken so far.
void continueChunked(std::string_view coded, size_t most, ChunkedBody& chunks);

/// Reads the chunked transfer coding (RFC 9112 sec 7.1) from the first byte
/// after the headers. The trailers are skipped, and what follows them is not
/// looked at. A body of more than `most` bytes is malformed as soon as a chunk
/// says so.
ChunkedBody decodeChunked(const std::string& coded, size_t most);

struct ReceivedRequest {
    std::string text;   ///< Up to the end of its body. Empty when nothing came.
    int refusal{0};     ///< 0 when it is whole, or else the status to answer.
};

/// Reads one request: the headers, and as much body as Content-Length says. It
/// is refused, and nothing may act on it, when it does not come whole by the
/// deadline or without a silence of `silenceMs` (408), when it is longer than
/// `most` or says so (413), when its length is not one number (400), and when
/// its body is in a transfer coding, chunked too (501, RFC 9112 sec 6.1).
ReceivedRequest receiveRequest(int fd, SocketDeadline deadline, int silenceMs, size_t most);

/// Ends what is sent and reads what is still coming, until the client closes or
/// is silent for a moment, or the deadline. Closing a socket with something
/// unread resets the connection, and the client may lose the answer with it
/// (RFC 9112 sec 9.6).
void finishSending(int fd, SocketDeadline deadline);

} // namespace AES67::Ravenna
