//
// TestUnloadedStreams.cpp
// AES67 core
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/UnloadedStreams.h"

using namespace AES67;

namespace {

const std::string kId = "01234567-89ab-cdef-fedc-ba9876543210";

std::string entry(const std::string& id, const std::string& name) {
    return R"({"sdp": {"sessionName": ")" + name + R"("}, "mapping": {"streamID": ")" + id + R"("}})";
}

} // namespace

TEST_CASE("An entry is kept as it is written, with what tells it from the others") {
    UnloadedStreams streams;
    streams.keep(entry(kId, "Mix \\\"1\\\""), "refused");
    streams.keep("{ \"nothing\": \"known\" }", "unreadable");
    REQUIRE(streams.all().size() == 2);
    CHECK(streams.all()[0].id == StreamID(kId));
    CHECK(streams.all()[0].name == "Mix \"1\"");
    CHECK(streams.all()[0].reason == "refused");
    CHECK(streams.all()[0].text == entry(kId, "Mix \\\"1\\\""));
    CHECK(streams.all()[1].id.isNull());
    CHECK(streams.all()[1].name.empty());
    CHECK(streams.all()[1].text == "{ \"nothing\": \"known\" }");
}

TEST_CASE("One is let go of at a time, by its id") {
    UnloadedStreams streams;
    streams.keep(entry("", "None"), "");
    streams.keep(entry(kId, "First"), "");
    streams.keep(entry(kId, "Second"), "");

    // No id is not the id of the one that has none.
    CHECK_FALSE(streams.forget(StreamID::null()));
    CHECK_FALSE(streams.forget(StreamID::generate()));
    REQUIRE(streams.all().size() == 3);

    CHECK(streams.forget(StreamID(kId)));
    REQUIRE(streams.all().size() == 2);
    CHECK(streams.all()[1].name == "Second");
    CHECK(streams.forget(StreamID(kId)));
    CHECK_FALSE(streams.forget(StreamID(kId)));
    streams.clear();
    CHECK(streams.all().empty());
}

TEST_CASE("All that are something are let go of together") {
    UnloadedStreams streams;
    for (const char* name : {"Same", "Other", "Same"}) streams.keep(entry("", name), "");
    streams.forgetIf([](const UnloadedStream& stream) { return stream.name == "Same"; });
    REQUIRE(streams.all().size() == 1);
    CHECK(streams.all().front().name == "Other");
}
