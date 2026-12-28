//
// TestDebugLog.cpp
// AES67 Core
//
// Where a line goes. On macOS it is a file, and a test that wrote there would
// write into the log of the driver this machine may be running, so the case
// is for the other systems, where it is the program's own error output.
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "Driver/DebugLog.h"

#include <unistd.h>

#include <cstdio>
#include <string>

#ifndef __APPLE__
TEST_CASE("Off macOS a line goes to the error output, whole") {
    std::FILE* captured = std::tmpfile();
    REQUIRE(captured != nullptr);
    (void)std::fflush(stderr);
    const int real = ::dup(STDERR_FILENO);
    REQUIRE(::dup2(::fileno(captured), STDERR_FILENO) >= 0);
    AES67_LOGF("stream %d stopped", 3);
    (void)std::fflush(stderr);
    REQUIRE(::dup2(real, STDERR_FILENO) >= 0);
    ::close(real);

    std::rewind(captured);
    char line[64] = {};
    REQUIRE(std::fgets(line, sizeof(line), captured) != nullptr);
    CHECK(std::string(line) == "stream 3 stopped\n");
    (void)std::fclose(captured);
}
#endif
