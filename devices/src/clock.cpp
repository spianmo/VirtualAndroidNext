// SPDX-License-Identifier: GPL-2.0-or-later
#include "van/devices/clock.h"

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>

#include "van/devices/log.h"

namespace van::devices {
namespace {

uint64_t steady_ns()
{
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                     std::chrono::steady_clock::now().time_since_epoch())
                                     .count());
}

constexpr auto kCancelWait = std::chrono::seconds(10);

}  // namespace

HostClock::HostClock() : origin_(steady_ns()) {}

uint64_t HostClock::now_ns() const { return steady_ns() - origin_; }

// Shared between the Timer and every callback it scheduled, so a callback
// that starts after the Timer is gone finds a stale generation and returns.
struct Timer::State {
    std::mutex mutex;
    std::condition_variable idle;
    TimerCallback callback;
    uint64_t generation = 0;
    uint64_t id = 0;
    unsigned firing = 0;
    std::thread::id firing_thread;
};

Timer::Timer(Scheduler* scheduler, TimerCallback callback)
    : scheduler_(scheduler), state_(std::make_shared<State>())
{
    state_->callback = std::move(callback);
}

Timer::~Timer() { cancel(); }

void Timer::arm_at(uint64_t deadline_ns)
{
    if (!scheduler_) return;
    uint64_t old_id;
    uint64_t generation;
    {
        std::lock_guard lock(state_->mutex);
        old_id = state_->id;
        state_->id = 0;
        generation = ++state_->generation;
    }
    if (old_id) {
        scheduler_->cancel(old_id);
    }
    // Holding the lock across schedule_at() keeps the callback from running
    // before the id is recorded (schedulers never run callbacks inside
    // schedule_at()).
    std::lock_guard lock(state_->mutex);
    if (generation != state_->generation) {
        return;  // re-armed or cancelled by another thread meanwhile
    }
    std::shared_ptr<State> state = state_;
    state_->id = scheduler_->schedule_at(deadline_ns, [state, generation] {
        {
            std::lock_guard callback_lock(state->mutex);
            if (generation != state->generation) return;
            state->firing++;
            state->firing_thread = std::this_thread::get_id();
        }
        state->callback();
        std::lock_guard callback_lock(state->mutex);
        state->firing--;
        state->firing_thread = {};
        if (generation == state->generation) {
            state->id = 0;
        }
        state->idle.notify_all();
    });
}

void Timer::arm_after(uint64_t delay_ns)
{
    if (!scheduler_) return;
    arm_at(scheduler_->clock().now_ns() + delay_ns);
}

void Timer::disarm()
{
    if (!scheduler_) return;
    uint64_t old_id;
    {
        std::lock_guard lock(state_->mutex);
        old_id = state_->id;
        state_->id = 0;
        ++state_->generation;
    }
    if (old_id) {
        scheduler_->cancel(old_id);
    }
}

void Timer::cancel()
{
    if (!scheduler_) return;
    disarm();
    std::unique_lock lock(state_->mutex);
    if (state_->firing_thread == std::this_thread::get_id()) {
        return;  // called from the callback itself
    }
    if (!state_->idle.wait_for(lock, kCancelWait, [this] { return state_->firing == 0; })) {
        // The callback would go on to touch the device being destroyed.
        log(LogLevel::Error, "timer", "a timer callback did not return within 10 s");
        std::abort();
    }
}

bool Timer::armed() const
{
    if (!scheduler_) return false;
    std::lock_guard lock(state_->mutex);
    return state_->id != 0 && state_->firing == 0;
}

}  // namespace van::devices
