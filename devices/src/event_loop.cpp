// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/event_loop.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>

#include "van/devices/log.h"

namespace van::devices {
namespace {

// Longest single wait, so deadlines on a clock that is not the host's steady
// clock (a guest clock can pause or jump) are re-evaluated regularly.
constexpr uint64_t kMaxSleepNs = 100 * kNsPerMs;

}  // namespace

EventLoop::EventLoop(const Clock& clock, std::string name, Start when) : clock_(clock), name_(std::move(name))
{
    if (when == Start::Now) start();
}

void EventLoop::start()
{
    std::lock_guard lock(mutex_);
    if (thread_.joinable() || stopping_) return;
    thread_ = std::thread([this] { run(); });
    thread_id_ = thread_.get_id();
}

bool EventLoop::started() const
{
    std::lock_guard lock(mutex_);
    return thread_.joinable();
}

EventLoop::~EventLoop() { stop(); }

void EventLoop::pause()
{
    std::lock_guard lock(mutex_);
    paused_ = true;
}

void EventLoop::resume()
{
    {
        std::lock_guard lock(mutex_);
        paused_ = false;
    }
    wake_.notify_all();
}

bool EventLoop::paused() const
{
    std::lock_guard lock(mutex_);
    return paused_;
}

uint64_t EventLoop::runs() const
{
    std::lock_guard lock(mutex_);
    return runs_;
}

void EventLoop::post(std::function<void()> task)
{
    {
        std::lock_guard lock(mutex_);
        if (!stopping_) {
            tasks_.push_back(std::move(task));
        }
    }
    // A dropped task is destroyed here, after the lock is released.
    wake_.notify_one();
}

uint64_t EventLoop::schedule_at(uint64_t deadline_ns, TimerCallback fn)
{
    uint64_t id;
    {
        std::lock_guard lock(mutex_);
        id = next_id_++;
        if (!stopping_) {
            timers_.emplace(std::make_pair(deadline_ns, id), std::move(fn));
            timer_deadline_.emplace(id, deadline_ns);
        }
    }
    // A dropped callback is destroyed with `fn`, after the lock is released.
    wake_.notify_one();
    return id;
}

bool EventLoop::cancel(uint64_t id)
{
    std::lock_guard lock(mutex_);
    auto it = timer_deadline_.find(id);
    if (it == timer_deadline_.end()) {
        return false;
    }
    timers_.erase(std::make_pair(it->second, id));
    timer_deadline_.erase(it);
    return true;
}

void EventLoop::run()
{
    std::unique_lock lock(mutex_);
    while (!stopping_) {
        if (paused_) {
            // held: no wake-up until the resume or the stop
            wake_.wait(lock, [this] { return stopping_ || !paused_; });
            continue;
        }
        if (!tasks_.empty()) {
            auto task = std::move(tasks_.front());
            tasks_.pop_front();
            runs_++;
            lock.unlock();
            task();
            task = nullptr;  // captures are destroyed without the loop lock
            lock.lock();
            continue;
        }
        const uint64_t now = clock_.now_ns();
        if (!timers_.empty() && timers_.begin()->first.first <= now) {
            auto node = timers_.extract(timers_.begin());
            timer_deadline_.erase(node.key().second);
            runs_++;
            lock.unlock();
            node.mapped()();
            node.mapped() = nullptr;
            lock.lock();
            continue;
        }
        uint64_t sleep = kMaxSleepNs;
        if (!timers_.empty()) {
            sleep = std::min(sleep, timers_.begin()->first.first - now);
        }
        wake_.wait_for(lock, std::chrono::nanoseconds(sleep));
    }
    // Dropped tasks and timers are destroyed without the loop lock: their
    // captures may release bookkeeping (VirtioMmioTransport) or post().
    std::deque<std::function<void()>> dropped_tasks;
    dropped_tasks.swap(tasks_);
    std::map<std::pair<uint64_t, uint64_t>, TimerCallback> dropped_timers;
    dropped_timers.swap(timers_);
    timer_deadline_.clear();
    lock.unlock();
    dropped_tasks.clear();
    dropped_timers.clear();
    lock.lock();
    exited_ = true;
    exited_cv_.notify_all();
}

void EventLoop::stop(uint64_t timeout_ns)
{
    {
        std::unique_lock lock(mutex_);
        if (!thread_.joinable()) {
            // Never started: drop what was posted, outside the lock.
            stopping_ = true;
            std::deque<std::function<void()>> dropped_tasks;
            dropped_tasks.swap(tasks_);
            std::map<std::pair<uint64_t, uint64_t>, TimerCallback> dropped_timers;
            dropped_timers.swap(timers_);
            timer_deadline_.clear();
            lock.unlock();
            return;
        }
        stopping_ = true;
        wake_.notify_all();
        if (on_loop_thread()) {
            log(LogLevel::Error, name_.c_str(), "stop() called on the loop thread");
            std::abort();
        }
        if (!exited_cv_.wait_for(lock, std::chrono::nanoseconds(timeout_ns),
                                 [this] { return exited_; })) {
            log(LogLevel::Error, name_.c_str(), "event loop thread did not stop in time");
            std::abort();
        }
    }
    thread_.join();
}

}  // namespace van::devices
