//
// RepeatingTask.h
// AES67 macOS Driver
// Something done again and again on a thread of its own, for as long as there
// is a reason to.
//
#pragma once

#include "Driver/DebugLog.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace AES67 {

class RepeatingTask {
public:
    /// `task` says whether to do it again after `interval`. One that throws is
    /// done again: nobody else could catch that, and it would end the process.
    RepeatingTask(std::function<bool()> task, std::chrono::milliseconds interval)
        : task_(std::move(task)), interval_(interval) {}
    ~RepeatingTask() { stop(); }

    RepeatingTask(const RepeatingTask&) = delete;
    RepeatingTask& operator=(const RepeatingTask&) = delete;

    /// There is something to do. The thread is made the first time, and sleeps
    /// from when the task says that it is done until this is called again.
    /// Nothing after stop().
    void wake() { wake(false); }
    /// The same, for something that has just been tried: after `interval`.
    void wakeLater() { wake(true); }

    /// For good. The task is not running, and will not run, when this returns.
    /// Not to be called by the task, nor with a lock held that it takes.
    void stop() {
        std::thread ending;
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            stopped_ = true;
            ending.swap(thread_);
        }
        signal_.notify_all();
        if (ending.joinable()) ending.join();
    }

private:
    void wake(bool later) {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) return;
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        wanted_ = true;
        later_ = later;
        signal_.notify_all();
    }

    bool done() noexcept {
        try {
            return !task_();
        } catch (...) {
            AES67_LOG("RepeatingTask: the task threw, and is done again");
            return false;
        }
    }

    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            signal_.wait(lock, [this] { return wanted_ || stopped_; });
            if (later_) signal_.wait_for(lock, interval_, [this] { return !later_ || stopped_; });
            later_ = false;
            if (stopped_) return;
            // Before the task and not after: a wake() while it runs may be about
            // something it has already passed over.
            wanted_ = false;
            lock.unlock();
            const bool again = !done();
            lock.lock();
            wanted_ = wanted_ || again;
            signal_.wait_for(lock, interval_, [this] { return stopped_; });
        }
    }

    const std::function<bool()> task_;
    const std::chrono::milliseconds interval_;
    std::mutex mutex_;
    std::condition_variable signal_;
    std::thread thread_;
    bool wanted_{false};
    bool later_{false};
    bool stopped_{false};
};

} // namespace AES67
