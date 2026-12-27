//
// HttpServer.h
// AES67 RAVENNA session layer
// The socket half of IS-05.
//
// Enough HTTP/1.1 to serve a connection API to a controller: GET and PATCH,
// a Content-Length body, one request per connection. No keep-alive, no
// chunked encoding, no TLS -- IS-05 over HTTPS is a deployment decision and
// belongs behind a proxy, not inside a daemon this size.
//
// The same shape as RtspServer: poll, accept, read, answer, close. Nothing
// here decides what a request means; ConnectionApi does.
//
#pragma once

#include "Ravenna/ConnectionApi.h"
#include "Ravenna/HttpRequest.h"
#include "Ravenna/ListenSocket.h"

#include <cstdint>
#include <functional>
#include <string>

namespace AES67::Ravenna {

class HttpServer {
public:
    /// What answers a request. The server does not know which API it is
    /// serving: this device serves two -- connection and channel mapping --
    /// and a server that knew about either would have to know about both.
    using Handler = std::function<ApiResponse(const std::string& method,
                                              const std::string& path,
                                              const std::string& body)>;

    explicit HttpServer(Handler handler) : handler_(std::move(handler)) {}
    ~HttpServer();

    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    bool start(uint16_t port, std::string& error, ListenOn reach = ListenOn::EveryInterface);
    void stop();

    /// Answers what is waiting. Returns how many requests were answered.
    size_t service();

    uint16_t port() const { return port_; }

private:
    void answer(int client, const ReceivedRequest& request);

    Handler handler_;
    int listener_ = -1;
    uint16_t port_ = 0;
};

/// Splits a request into its method, its path and its body. False when the
/// text is not an HTTP request. The query string is dropped: nothing in this
/// API reads one, and leaving it on the path would fail every match. What is
/// left is percent-decoded, because that is how a client is entitled to write
/// a path and the APIs behind this compare it literally.
bool parseHttpRequest(const std::string& text, std::string& method, std::string& path,
                      std::string& body);

/// The status line, the headers and the body. `contentType` is written even
/// for an empty body, because a controller reads it before it reads the body.
std::string buildHttpResponse(int status, const std::string& contentType,
                              const std::string& body);

}  // namespace AES67::Ravenna
