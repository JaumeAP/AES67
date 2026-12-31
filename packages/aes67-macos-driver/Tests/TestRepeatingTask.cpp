//
// TestRepeatingTask.cpp
// AES67 macOS Driver
//
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include "doctest.h"

#include "NetworkEngine/RepeatingTask.h"
#include "support/WaitFor.h"

#include <atomic>
#include <chrono>
#include <stdexcept>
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

TEST_CASE("Woken For Later It Waits Its Interval, And A Wake Ends That") {
    using Clock = std::chrono::steady_clock;
    std::atomic<int> runs{0};
    RepeatingTask task([&] { ++runs; return false; }, 200ms);
    const Clock::time_point before = Clock::now();
    task.wakeLater();
    CHECK(waitFor([&] { return runs == 1; }, 5s));
    CHECK(Clock::now() - before >= 200ms);

    RepeatingTask rare([&] { ++runs; return false; }, 1h);
    rare.wakeLater();
    std::this_thread::sleep_for(50ms);
    CHECK(runs == 1);
    rare.wake();
    CHECK(waitFor([&] { return runs == 2; }, 5s));
}

TEST_CASE("Woken For Later While It Runs It Waits Its Interval Once") {
    using Clock = std::chrono::steady_clock;
    std::atomic<int> runs{0};
    RepeatingTask* self = nullptr;
    Clock::time_point first;
    Clock::time_point second;
    RepeatingTask task(
        [&] {
            if (++runs == 1) {
                self->wakeLater();
                first = Clock::now();
            } else {
                second = Clock::now();
            }
            return false;
        },
        500ms);
    self = &task;
    task.wake();
    REQUIRE(waitFor([&] { return runs == 2; }, 5s));
    task.stop();
    CHECK(second - first >= 500ms);
    CHECK(second - first < 900ms);
}

TEST_CASE("A Task That Throws Is Done Again") {
    std::atomic<int> runs{0};
    RepeatingTask task(
        [&]() -> bool {
            if (++runs < 3) throw std::runtime_error("no memory");
            return false;
        },
        1ms);
    task.wake();
    CHECK(waitFor([&] { return runs == 3; }, 5s));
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
