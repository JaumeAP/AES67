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
        // The last line is in the body.
        const std::string text = "PATCH /x HTTP/1.1" + end + "X-Uncompressed-Content-Length: 500" +
                                 end + "Note: Content-Length: 7" + end + "cOnTeNt-lEnGtH:  30 " +
                                 end + end + "Content-Length: 1" + end;
        CAPTURE(end);
        CHECK(bodyFraming(text).kind == BodyFraming::Kind::Length);
        CHECK(bodyFraming(text).length == 30);
    }
    // The first line is no header.
    CHECK(bodyFraming("Content-Length: 3\r\n\r\n").kind == BodyFraming::Kind::NotStated);
    CHECK(bodyFraming("").kind == BodyFraming::Kind::NotStated);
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
    CHECK(framing("Transfer-Encoding: Chunked\r\n").kind == Kind::Chunked);
    CHECK(framing("Transfer-Encoding: gzip\r\n").kind == Kind::Coded);
    CHECK(framing("Transfer-Encoding: gzip\r\n").coding == "gzip");
    CHECK(framing("Transfer-Encoding: identity, chunked\r\n").kind == Kind::Coded);
    CHECK(framing("Transfer-Encoding: gzip\r\nTransfer-Encoding: chunked\r\n").kind == Kind::Coded);
    CHECK(framing("Transfer-Encoding: gzip\r\nTransfer-Encoding: chunked\r\n").coding ==
          "gzip, chunked");
    CHECK(framing("Transfer-Encoding: identity\r\n").kind == Kind::NotStated);
    CHECK(framing("Transfer-Encoding: identity\r\nContent-Length: 2\r\n").length == 2);
    CHECK(framing("Content-Length: 2\r\nTransfer-Encoding: chunked\r\n").kind == Kind::Malformed);
}

TEST_CASE("Chunks are put together as RFC 9112 sec 7.1 says, or refused") {
    using State = ChunkedBody::State;
    constexpr size_t kMost = 64;
    const auto stateOf = [](const std::string& coded) { return decodeChunked(coded, kMost).state; };

    // Sizes in either case and with zeros before them, extensions, a chunk that
    // has line ends in it, and trailers. Cut anywhere, it is not whole.
    const std::string whole = "4;name=\"a;b\"\r\nWiki\r\n00c ; x\r\n\r\npedia\r\n0\r\n\r\n0;last\r\n"
                              "Expires: never\r\nX: y\r\n\r\n";
    for (size_t length = 0; length < whole.size(); ++length) {
        CAPTURE(length);
        CHECK(stateOf(whole.substr(0, length)) == State::NotWhole);
    }
    CHECK(stateOf(whole) == State::Whole);
    CHECK(decodeChunked(whole, kMost).body == "Wiki\r\npedia\r\n0\r\n");
    CHECK(decodeChunked(whole + "HTTP/1.1", kMost).body == "Wiki\r\npedia\r\n0\r\n");
    CHECK(stateOf("0\r\n\r\n") == State::Whole);

    for (const std::string size : {"", " 4", "-4", "+4", "0x4", "4 4", "four", "4\"",
                                   "FFFFFFFFFFFFFFFF", "10000000000000004", "41"}) {
        CAPTURE(size);
        CHECK(stateOf(size + "\r\nWiki\r\n0\r\n\r\n") == State::Malformed);
    }
    CHECK(stateOf("4\nWiki\r\n0\r\n\r\n") == State::Malformed);
    CHECK(stateOf("4\r\nWikipedia\r\n0\r\n\r\n") == State::Malformed);
    CHECK(stateOf("0\r\nX: y\n\r\n") == State::Malformed);

    // The limit is for all of them together.
    const std::string half = "20\r\n" + std::string(32, 'a') + "\r\n";
    CHECK(decodeChunked(half + half + "0\r\n\r\n", kMost).body.size() == kMost);
    CHECK(stateOf(half + half + "1\r\na\r\n0\r\n\r\n") == State::Malformed);
}

TEST_CASE("Chunks read piece by piece are the same as read at once") {
    const std::string whole = "4;x\r\nWiki\r\n5\r\npedia\r\n0\r\nX: y\r\n\r\n";
    ChunkedBody chunks;
    for (size_t length = 1; length <= whole.size(); ++length) {
        CAPTURE(length);
        continueChunked(std::string_view(whole).substr(0, length), 64, chunks);
        CHECK((chunks.state == ChunkedBody::State::Whole) == (length == whole.size()));
    }
    CHECK(chunks.body == "Wikipedia");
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
