//
// TestRepeatingTask.cpp
// AES67 macOS Driver
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RepeatingTask.h"
#include "support/PTPServiceFixture.h"

#include <atomic>
#include <chrono>
#include <thread>

using namespace AES67;
using AES67::TestSupport::waitFor;
using namespace std::chrono_literals;

TEST_CASE("It Goes On Until The Task Is Done, And Again When It Is Woken") {
    std::atomic<int> runs{0};
    std::atomic<int> wanted{3};
    RepeatingTask task([&] { return ++runs < wanted; }, 1ms);
    std::this_thread::sleep_for(20ms);
    CHECK(runs == 0);

    task.wake();
    CHECK(waitFor([&] { return runs == 3; }, 5s));
    std::this_thread::sleep_for(50ms);
    CHECK(runs == 3);

    wanted = 5;
    task.wake();
    CHECK(waitFor([&] { return runs == 5; }, 5s));
}

TEST_CASE("A Wake While The Task Runs Is Not Lost") {
    std::atomic<int> runs{0};
    RepeatingTask* self = nullptr;
    RepeatingTask task(
        [&] {
            if (++runs == 1) self->wake();
            return false;
        },
        1ms);
    self = &task;
    task.wake();
    CHECK(waitFor([&] { return runs == 2; }, 5s));
}

TEST_CASE("After Stop Nothing Runs, Woken Or Not") {
    std::atomic<int> runs{0};
    RepeatingTask task(
        [&] {
            ++runs;
            return true;
        },
        1h);
    task.wake();
    REQUIRE(waitFor([&] { return runs == 1; }, 5s));

    const auto before = std::chrono::steady_clock::now();
    task.stop();   // and not after the hour
    CHECK(std::chrono::steady_clock::now() - before < 10s);
    task.wake();
    std::this_thread::sleep_for(50ms);
    CHECK(runs == 1);
}
