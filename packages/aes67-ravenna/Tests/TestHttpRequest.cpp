//
// TestHttpRequest.cpp
// AES67 RAVENNA
//
// Where a message's headers end, what one of them says and how long the body
// is. What a server does with a request that does not come whole is in
// TestListenSocket and in the driver's TestConnectionAPI.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Ravenna/HttpRequest.h"
#include "Ravenna/HttpServer.h"

#include <limits>
#include <string>

using namespace AES67::Ravenna;

TEST_CASE("The headers end at the first empty line, however lines end") {
    // RFC 9112 sec 2.2: a bare line feed may be taken for a line's end.
    CHECK(endOfHeaders("GET / HTTP/1.1\r\n\r\nbody") == 18);
    CHECK(endOfHeaders("GET / HTTP/1.1\n\nbody") == 16);
    CHECK(endOfHeaders("GET / HTTP/1.1\nA: b\n\r\nbody") == 22);
    CHECK(endOfHeaders("GET / HTTP/1.1\r\nA: b\r\n") == std::string::npos);
    CHECK(endOfHeaders("GET / HTTP/1.1\r\n\r") == std::string::npos);
    CHECK(endOfHeaders("") == std::string::npos);

    // The one that comes first, and not the one in the body.
    std::string method;
    std::string path;
    std::string body;
    REQUIRE(parseHttpRequest("PATCH /x HTTP/1.1\nA: b\n\n{\r\n\r\n}", method, path, body));
    CHECK(body == "{\r\n\r\n}");
    REQUIRE(parseHttpRequest("PATCH /x HTTP/1.1\r\nA: b\r\n\r\n{\n\n}", method, path, body));
    CHECK(body == "{\n\n}");
}

TEST_CASE("A header is a line of its own, written in any case") {
    for (const std::string end : {"\r\n", "\n"}) {
        const std::string text = "PATCH /x HTTP/1.1" + end + "X-Uncompressed-Content-Length: 500" +
                                 end + "Note: Content-Length: 7" + end + "cOnTeNt-lEnGtH:  30 " +
                                 end + "Empty:" + end + end + "Late: 1" + end;
        CAPTURE(end);
        CHECK(headerValue(text, "Content-Length") == "30");
        CHECK(headerValue(text, "content-length") == "30");
        CHECK(headerValue(text, "Empty") == "");
        CHECK_FALSE(headerValue(text, "Uncompressed-Content-Length").has_value());
        CHECK_FALSE(headerValue(text, "Late").has_value());  // that is the body
    }
    CHECK_FALSE(headerValue("Content-Length: 3\r\n\r\n", "Content-Length").has_value());
    CHECK_FALSE(headerValue("", "Content-Length").has_value());
}

TEST_CASE("Where a body ends is said in one way or not at all") {
    // RFC 9112 sec 6.3.
    using Kind = BodyFraming::Kind;
    const auto framing = [](const std::string& headers) {
        return bodyFraming("PATCH /x HTTP/1.1\r\n" + headers + "\r\n{}");
    };
    CHECK(framing("").kind == Kind::NotStated);
    CHECK(framing("Content-Length: 2\r\n").kind == Kind::Length);
    CHECK(framing("Content-Length: 2\r\n").length == 2);
    CHECK(framing("Content-Length: 2\r\ncontent-length: 2\r\n").length == 2);
    CHECK(framing("Content-Length: 2\r\nContent-Length: 3\r\n").kind == Kind::Malformed);
    CHECK(framing("Content-Length: 2\r\nContent-Length: x\r\n").kind == Kind::Malformed);
    CHECK(framing("Content-Length: two\r\n").kind == Kind::Malformed);
    CHECK(framing("Content-Length: 2\r\nTransfer-Encoding: chunked\r\n").kind == Kind::Coded);
}

TEST_CASE("A number is digits and nothing else") {
    CHECK(digitsOnly("0") == size_t{0});
    CHECK(digitsOnly("0030") == size_t{30});
    for (const std::string text : {"", " 3", "3 ", "-1", "+3", "3x", "0x3", "3, 3", "soon"}) {
        CAPTURE(text);
        CHECK_FALSE(digitsOnly(text).has_value());
    }
    constexpr size_t kLargest = std::numeric_limits<size_t>::max();
    CHECK(digitsOnly(std::to_string(kLargest)) == kLargest);
    CHECK(digitsOnly(std::to_string(kLargest - 1)) == kLargest - 1);
    CHECK(digitsOnly(std::to_string(kLargest) + "0") == kLargest);
}
