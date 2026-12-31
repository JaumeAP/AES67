//
// TestRtspCodec.cpp
// AES67 RAVENNA session layer
//
// The RTSP messages of a client, without a socket: the request it writes and
// the response a server sends back. A response comes from a server this code
// did not write -- a Content-Length taken at its word is std::terminate for the
// whole audio daemon -- so much of what follows is about what is refused.
//

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Ravenna/RtspCodec.h"

#include <string>

using namespace AES67::Ravenna;

TEST_CASE("A request is a request line, CSeq, User-Agent, headers and an empty line") {
    // RFC 2326 sec 6 and 12.
    CHECK(RtspCodec::buildRequest("DESCRIBE", "rtsp://h:554/x", 1, "Agent/1.0",
                                  {{"Accept", "application/sdp"}}) ==
          "DESCRIBE rtsp://h:554/x RTSP/1.0\r\n"
          "CSeq: 1\r\n"
          "User-Agent: Agent/1.0\r\n"
          "Accept: application/sdp\r\n"
          "\r\n");

    // No headers of its own: nothing but the two every request has.
    CHECK(RtspCodec::buildRequest("TEARDOWN", "/x", 9, "A") ==
          "TEARDOWN /x RTSP/1.0\r\nCSeq: 9\r\nUser-Agent: A\r\n\r\n");
}

TEST_CASE("A request URI is written as given") {
    // Encoding is encodeURL's; doing it twice is not this function's business.
    CHECK(RtspCodec::buildRequest("PLAY", "/a b", 1, "A").rfind("PLAY /a b RTSP/1.0\r\n", 0) == 0);
}

TEST_CASE("A URL is escaped where a request line cannot carry it") {
    CHECK(RtspCodec::encodeURL("rtsp://h:554/by-name/Studio Mic") ==
          "rtsp://h:554/by-name/Studio%20Mic");
    CHECK(RtspCodec::encodeURL("+',;") == "%2B%27%2C%3B");
    CHECK(RtspCodec::encodeURL("\r\n\t\x7F\xC3\xBC") == "%0D%0A%09%7F%C3%BC");
    CHECK(RtspCodec::encodeURL(std::string("\0", 1)) == "%00");

    // What a path is made of, and what is encoded already, stay.
    CHECK(RtspCodec::encodeURL("/a-b_c.d~e:f%20g") == "/a-b_c.d~e:f%20g");
}

TEST_CASE("Header names are found whatever their case") {
    // RFC 2326 sec 4.2: "Field names are case-insensitive".
    const auto response = RtspCodec::parseResponse(
        "RTSP/1.0 200 OK\r\ncseq: 3\r\nCONTENT-LENGTH: 5\r\nsession: 77\r\n\r\nv=0\r\ntrailing");
    REQUIRE(response.has_value());
    // The body stops where the length says, so the length was found.
    CHECK(response->body == "v=0\r\n");
    REQUIRE(response->headers.count("CSeq") == 1);
    CHECK(response->headers.at("CSeq") == "3");
    CHECK(response->headers.count("Session") == 1);
    CHECK(response->headers.count("Sessions") == 0);
}

TEST_CASE("A response is a status, headers and a body") {
    const std::string text =
        "RTSP/1.0 200 OK\r\n"
        "CSeq: 3\r\n"
        "Content-Type: application/sdp\r\n"
        "Content-Length: 15\r\n"
        "\r\n"
        "v=0\r\ns=Studio\r\n";

    const auto response = RtspCodec::parseResponse(text);
    REQUIRE(response.has_value());
    CHECK(response->statusCode == 200);
    CHECK(response->statusMessage == "OK");
    CHECK(response->isSuccess());
    CHECK(response->headers.at("CSeq") == "3");
    CHECK(response->headers.at("Content-Type") == "application/sdp");
    CHECK(response->body == "v=0\r\ns=Studio\r\n");
}

TEST_CASE("A failure status is read as one") {
    const auto notFound = RtspCodec::parseResponse(
        "RTSP/1.0 404 Not Found\r\nCSeq: 4\r\nContent-Length: 0\r\n\r\n");
    REQUIRE(notFound.has_value());
    CHECK(notFound->statusCode == 404);
    CHECK_FALSE(notFound->isSuccess());
    CHECK(notFound->body.empty());

    const auto unimplemented =
        RtspCodec::parseResponse("RTSP/1.0 501 Not Implemented\r\nCSeq: 5\r\n\r\n");
    REQUIRE(unimplemented.has_value());
    CHECK(unimplemented->statusCode == 501);
    CHECK_FALSE(unimplemented->isSuccess());
}

TEST_CASE("A response with a Content-Length this will not honour is none") {
    // The header arrives from an unauthenticated server. A gigabyte is a
    // request to allocate one, garbage is not a number to trust, and of two
    // lengths neither is; all end without a response, rather than with part of
    // a body or an exception out of coreaudiod.
    for (const std::string length : {"1073741824", "soon", "-1", "5x", "",
                                     "5\r\nContent-Length: 3", "3\r\nContent-Length: 5"}) {
        CAPTURE(length);
        CHECK_FALSE(RtspCodec::parseResponse("RTSP/1.0 200 OK\r\nContent-Length: " + length +
                                             "\r\n\r\nv=0\r\n")
                        .has_value());
    }
    const auto twice = RtspCodec::parseResponse(
        "RTSP/1.0 200 OK\r\nContent-Length: 5\r\ncontent-length: 5\r\n\r\nv=0\r\nmore");
    REQUIRE(twice.has_value());
    CHECK(twice->body == "v=0\r\n");
}

TEST_CASE("A body is readable up to a megabyte and no further") {
    CHECK(RtspCodec::parseResponse("RTSP/1.0 200 OK\r\nContent-Length: 1048576\r\n\r\n")
              .has_value());
    CHECK_FALSE(RtspCodec::parseResponse("RTSP/1.0 200 OK\r\nContent-Length: 1048577\r\n\r\n")
                    .has_value());
}

TEST_CASE("The text so far says how long the whole answer is, or that it is refused") {
    const std::string head = "RTSP/1.0 200 OK\r\nContent-Length: 5\r\n\r\n";

    // Without the empty line nothing is known yet.
    const auto part = RtspCodec::expected(head.substr(0, head.size() - 2));
    CHECK_FALSE(part.refused);
    CHECK(part.size == std::string::npos);

    const auto stated = RtspCodec::expected(head + "v=");
    CHECK_FALSE(stated.refused);
    CHECK(stated.size == head.size() + 5);

    // No length: whole where the headers end.
    const std::string bare = "RTSP/1.0 200 OK\r\n\r\n";
    CHECK(RtspCodec::expected(bare + "more").size == bare.size());

    for (const std::string header : {"Content-Length: 1048577", "Content-Length: soon",
                                     "Transfer-Encoding: chunked"}) {
        CAPTURE(header);
        CHECK(RtspCodec::expected("RTSP/1.0 200 OK\r\n" + header + "\r\n\r\n").refused);
    }
}

TEST_CASE("A body shorter than declared is what arrived, not zero padding") {
    // The parser is only handed what the reader took for a whole answer. It
    // adds nothing to one that is not.
    const auto response = RtspCodec::parseResponse(
        "RTSP/1.0 200 OK\r\nContent-Length: 64\r\n\r\nv=0\r\n");
    REQUIRE(response.has_value());
    CHECK(response->body == "v=0\r\n");
}

TEST_CASE("Without a Content-Length the body is what is left") {
    // Some servers just close the connection instead of counting.
    const auto response = RtspCodec::parseResponse(
        "RTSP/1.0 200 OK\r\nCSeq: 1\r\n\r\nv=0\r\ns=No Length\r\n");
    REQUIRE(response.has_value());
    CHECK(response->statusCode == 200);
    CHECK(response->body == "v=0\r\ns=No Length\r\n");
}

TEST_CASE("Header values are trimmed, and a line without a colon is not one") {
    const auto response = RtspCodec::parseResponse(
        "RTSP/1.0 200 OK\r\n"
        "CSeq:    7   \r\n"
        "this line has no colon\r\n"
        "Session: 12345678\r\n"
        "Server:  \r\n"
        "\r\n");
    REQUIRE(response.has_value());
    CHECK(response->headers.at("CSeq") == "7");
    CHECK(response->headers.at("Session") == "12345678");
    CHECK(response->headers.at("Server") == "  ");
    CHECK(response->headers.count("this line has no colon") == 0);
}

TEST_CASE("Nothing where a response goes is nothing, not a zero") {
    // An empty read has to come back as no response at all: a
    // default-constructed one would read as status 0 and be mistaken for a
    // server that answered.
    CHECK_FALSE(RtspCodec::parseResponse("").has_value());
}
