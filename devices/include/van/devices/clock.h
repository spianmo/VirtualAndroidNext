// SPDX-License-Identifier: GPL-2.0-or-later
//
// Time for the device models. A Clock reads monotonic nanoseconds of guest
// time; a Scheduler, provided by the embedder, runs timer callbacks. Models
// never create threads for timers themselves.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

namespace van::devices {

inline constexpr uint64_t kNsPerMs = 1'000'000;
inline constexpr uint64_t kNsPerSec = 1'000'000'000;

class Clock {
public:
    virtual ~Clock() = default;
    // Monotonic guest time in nanoseconds. Thread-safe.
    virtual uint64_t now_ns() const = 0;
};

// std::chrono::steady_clock, zero at construction.
class HostClock final : public Clock {
public:
    HostClock();
    uint64_t now_ns() const override;

private:
    uint64_t origin_;
};

using TimerCallback = std::function<void()>;

class Scheduler {
public:
    virtual ~Scheduler() = default;
    // The clock the deadlines refer to.
    virtual const Clock& clock() const = 0;
    // Runs `fn` once on a scheduler thread when clock().now_ns() >= deadline,
    // never synchronously inside schedule_at(). Returns a non-zero id.
    // Thread-safe.
    virtual uint64_t schedule_at(uint64_t deadline_ns, TimerCallback fn) = 0;
    // Removes a callback that has not started; true if it was removed. Never
    // waits for a running callback. Thread-safe.
    virtual bool cancel(uint64_t id) = 0;
    // True on a thread that runs this scheduler's callbacks: a call that
    // waits for one of them (a device's timer) must not wait there. A
    // scheduler that cannot tell says false.
    virtual bool on_scheduler_thread() const { return false; }
};

// One re-armable timer of a device, on top of a Scheduler.
//  - arm_at() / arm_after() / disarm() never wait, so a device may call them
//    with its own lock held. A callback that is already running when they are
//    called still completes: callbacks re-check device state under the lock.
//  - cancel() and the destructor also wait for a running callback to
//    return (10 s at most, then the process aborts). Never call them with a
//    lock the callback takes, and never from the callback itself. Declare Timer members last in a device, so
//    they are destroyed before the state their callbacks touch.
class Timer {
public:
    Timer(Scheduler* scheduler, TimerCallback callback);
    ~Timer();
    Timer(const Timer&) = delete;
    Timer& operator=(const Timer&) = delete;

    bool usable() const { return scheduler_ != nullptr; }
    // Replaces any pending expiry. No-op without a scheduler.
    void arm_at(uint64_t deadline_ns);
    void arm_after(uint64_t delay_ns);
    void disarm();
    void cancel();
    bool armed() const;

private:
    struct State;
    Scheduler* scheduler_;
    std::shared_ptr<State> state_;
};

}  // namespace van::devices
