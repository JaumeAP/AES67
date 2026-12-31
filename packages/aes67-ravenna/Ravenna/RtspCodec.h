//
// RtspCodec.h
// AES67 RAVENNA session layer
// The messages of an RTSP client: a request written, a response read
// (RFC 2326). Text in and text out; the socket is the caller's.
//
// The server's half, a request read and a response written, is
// RtspMessages.h.
//
#pragma once

#include <cstddef>
#include <map>
#include <optional>
#include <string>

namespace AES67::Ravenna {

struct RTSPResponse {
    /// Header names compare without regard to case (RFC 2326 sec 4.2): a
    /// server that writes "content-length" has said how long its body is.
    struct HeaderNameLess {
        bool operator()(const std::string& a, const std::string& b) const;
    };

    int statusCode{0};
    std::string statusMessage;
    std::map<std::string, std::string, HeaderNameLess> headers;
    std::string body;

    bool isSuccess() const { return statusCode >= 200 && statusCode < 300; }
};

namespace RtspCodec {

/// A URL as a request line can carry it: blanks, controls, bytes above 0x7E,
/// '+', apostrophe, comma and semicolon percent-encoded. What is already
/// encoded stays as it is.
std::string encodeURL(const std::string& url);

/// A whole request, without a body. The URI goes out as given, so it is
/// encoded already.
std::string buildRequest(const std::string& method,
                         const std::string& uri,
                         int cseq,
                         const std::string& userAgent,
                         const std::map<std::string, std::string>& headers = {});

/// What the text of an answer so far says about the whole of it.
struct Expected {
    /// Its body is not one this reads: in a transfer coding, or of a length
    /// that is not one number or is over a megabyte.
    bool refused{false};
    /// The bytes the text has to reach to be whole; npos while the headers
    /// have not ended. An answer that states no length is whole at their end.
    size_t size{std::string::npos};
};
Expected expected(const std::string& text);

/// Parse an RTSP response: status line, headers, and a body bounded by
/// Content-Length. Nothing for a response without a status line, nor for one
/// that expected() refuses.
std::optional<RTSPResponse> parseResponse(const std::string& response);

} // namespace RtspCodec

} // namespace AES67::Ravenna
