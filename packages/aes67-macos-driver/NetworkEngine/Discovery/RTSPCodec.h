//
// RTSPCodec.h
// AES67 macOS Driver
// The messages of an RTSP client: a request written, a response read
// (RFC 2326). Text in and text out; the socket is RTSPClient's.
//
// The server's half, a request read and a response written, is
// aes67-ravenna's Ravenna/RtspMessages.h.
//

#pragma once

#include "Ravenna/HTTPClient.h"  // toLower
#include "Ravenna/HttpRequest.h"
#include <map>
#include <optional>
#include <string>

namespace AES67 {

//
// RTSP Response
//
struct RTSPResponse {
    /// Header names compare without regard to case (RFC 2326 sec 4.2): a
    /// server that writes "content-length" has said how long its body is.
    struct HeaderNameLess {
        bool operator()(const std::string& a, const std::string& b) const {
            return toLower(a) < toLower(b);
        }
    };

    int statusCode{0};
    std::string statusMessage;
    std::map<std::string, std::string, HeaderNameLess> headers;
    std::string body;

    bool isSuccess() const { return statusCode >= 200 && statusCode < 300; }
};

namespace RTSPCodec {

/// A URL as a request line can carry it: blanks, controls, bytes above 0x7E,
/// '+', apostrophe, comma and semicolon percent-encoded. What is already
/// encoded stays as it is.
std::string encodeURL(const std::string& url);

/// A whole request. The URI goes out as given, so it is encoded already. A
/// body that is not empty is announced as SDP, with its length.
std::string buildRequest(const std::string& method,
                         const std::string& uri,
                         int cseq,
                         const std::string& userAgent,
                         const std::map<std::string, std::string>& headers = {},
                         const std::string& body = "");

/// Whether the body is one this reads: of a length that is one number and not
/// over a megabyte, or of none.
bool isReadable(const Ravenna::BodyFraming& framing);

/// Parse an RTSP response: status line, headers, and a body bounded by
/// Content-Length. Nothing for a response without a status line, nor for one
/// whose body is not readable.
std::optional<RTSPResponse> parseResponse(const std::string& response);

} // namespace RTSPCodec

} // namespace AES67
