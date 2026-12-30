//
// TestPTPPathDelayFilter.cpp
// AES67 Core tests
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/PTP/PTPPathDelayFilter.h"

#include <cstdint>

using AES67::PTPPathDelayFilter;

TEST_CASE("The delay is the least of the last eight") {
    PTPPathDelayFilter filter;
    CHECK(filter.add(100) == 100);
    for (int i = 0; i < 7; ++i) CHECK(filter.add(900) == 100);
    CHECK(filter.add(900) == 900);  // the 100 has left the window
}

TEST_CASE("What is no delay is not kept") {
    PTPPathDelayFilter filter;
    CHECK_FALSE(filter.add(-1));
    CHECK_FALSE(filter.add(PTPPathDelayFilter::kMaxDelayNs + 1));
    CHECK(filter.add(PTPPathDelayFilter::kMaxDelayNs) == PTPPathDelayFilter::kMaxDelayNs);
    CHECK(filter.add(0) == 0);
}

TEST_CASE("Clearing forgets the history") {
    PTPPathDelayFilter filter;
    CHECK(filter.add(100) == 100);
    filter.clear();
    CHECK(filter.add(900) == 900);
}
