// SPDX-License-Identifier: GPL-2.0-or-later
//
// A simple event loop for device worker threads: one host thread that runs
// posted tasks in order and timer callbacks at their deadlines. Embedders may
// use it as the Executor of a virtio device and as the Scheduler of the board,
// or provide their own implementations of those interfaces.
#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>

#include "van/devices/clock.h"

namespace van::devices {

class Executor {
public:
    virtual ~Executor() = default;
    // Runs `task` later on an executor thread, never inside post(). An
    // executor that stops destroys the tasks it will not run (or does so
    // inside post() once stopped); a task is never kept alive without being
    // run. Thread-safe; callers may hold their own locks.
    virtual void post(std::function<void()> task) = 0;
};

class EventLoop final : public Executor, public Scheduler {
public:
    enum class Start { Now, Later };

    // `clock` must outlive the loop. The thread starts at construction, or
    // with Start::Later at start(); tasks and timers posted before then wait
    // for it (an embedder that builds the board before it may create
    // threads, as the UML runtime does).
    explicit EventLoop(const Clock& clock, std::string name = "van-devices", Start when = Start::Now);
    ~EventLoop() override;
    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;

    void post(std::function<void()> task) override;

    const Clock& clock() const override { return clock_; }
    uint64_t schedule_at(uint64_t deadline_ns, TimerCallback fn) override;
    bool cancel(uint64_t id) override;
    bool on_scheduler_thread() const override { return on_loop_thread(); }

    // Stops the thread after the task that is running; pending tasks and
    // timers are destroyed without running (outside the loop's lock), and
    // later post()/schedule_at() calls drop theirs. Waits at most
    // `timeout_ns` and aborts the process if the thread does not stop (a
    // callback hung). Idempotent.
    void stop(uint64_t timeout_ns = 10 * kNsPerSec);

    // Starts the thread of a Start::Later loop (the calling thread's signal
    // mask is inherited). No-op once started or stopped.
    void start();
    bool started() const;

    // Holds the loop (the guest is paused): after the task or callback
    // that runs now, none runs until resume(), and the thread waits without
    // waking up. Tasks posted and timers armed meanwhile are kept, and a
    // timer whose deadline passed meanwhile runs at the resume, as after a
    // suspension of the process. stop() still stops a held loop. Returns at
    // once; idempotent; any thread.
    void pause();
    void resume();
    bool paused() const;
    // Tasks and timer callbacks run so far (it does not move while held).
    // Any thread.
    uint64_t runs() const;

    bool on_loop_thread() const { return std::this_thread::get_id() == thread_id_; }

private:
    void run();

    const Clock& clock_;
    std::string name_;
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::condition_variable exited_cv_;
    std::deque<std::function<void()>> tasks_;
    std::map<std::pair<uint64_t, uint64_t>, TimerCallback> timers_;  // (deadline, id)
    std::unordered_map<uint64_t, uint64_t> timer_deadline_;          // id -> deadline
    uint64_t next_id_ = 1;
    uint64_t runs_ = 0;
    bool stopping_ = false;
    bool paused_ = false;
    bool exited_ = false;
    std::thread::id thread_id_;
    std::thread thread_;
};

}  // namespace van::devices
