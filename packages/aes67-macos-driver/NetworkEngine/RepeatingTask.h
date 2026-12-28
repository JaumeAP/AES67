//
// RepeatingTask.h
// AES67 macOS Driver
// Something done again and again on a thread of its own, for as long as there
// is a reason to.
//
#pragma once

#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace AES67 {

class RepeatingTask {
public:
    /// `task` says whether to do it again after `interval`. It must not throw.
    RepeatingTask(std::function<bool()> task, std::chrono::milliseconds interval)
        : task_(std::move(task)), interval_(interval) {}
    ~RepeatingTask() { stop(); }

    RepeatingTask(const RepeatingTask&) = delete;
    RepeatingTask& operator=(const RepeatingTask&) = delete;

    /// There is something to do. The thread is made the first time, and sleeps
    /// from when the task says that it is done until this is called again.
    /// Nothing after stop().
    void wake() {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (stopped_) return;
        if (!thread_.joinable()) thread_ = std::thread([this] { run(); });
        wanted_ = true;
        signal_.notify_all();
    }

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
    void run() {
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            signal_.wait(lock, [this] { return wanted_ || stopped_; });
            if (stopped_) return;
            // Before the task and not after: a wake() while it runs may be about
            // something it has already passed over.
            wanted_ = false;
            lock.unlock();
            const bool again = task_();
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
    bool stopped_{false};
};

} // namespace AES67
