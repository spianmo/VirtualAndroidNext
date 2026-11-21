// SPDX-License-Identifier: GPL-2.0-or-later
//
// A Scheduler driven by the test: callbacks run on the test thread, at
// their deadlines, inside advance().
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <utility>

#include "van/devices/clock.h"

namespace van_test {

class ManualClock final : public van::devices::Clock {
public:
    uint64_t now_ns() const override { return now.load(); }
    std::atomic<uint64_t> now{1'000'000'000};
};

class ManualScheduler final : public van::devices::Scheduler {
public:
    const van::devices::Clock& clock() const override { return clock_; }
    uint64_t schedule_at(uint64_t deadline_ns, van::devices::TimerCallback fn) override
    {
        std::lock_guard lock(mutex_);
        const uint64_t id = next_id_++;
        timers_[id] = Entry{deadline_ns, std::move(fn)};
        return id;
    }
    bool cancel(uint64_t id) override
    {
        std::lock_guard lock(mutex_);
        return timers_.erase(id) != 0;
    }
    // Moves the clock to `t`, running each due callback at its deadline.
    void advance_to(uint64_t t)
    {
        for (;;) {
            van::devices::TimerCallback fn;
            {
                std::lock_guard lock(mutex_);
                auto best = timers_.end();
                for (auto it = timers_.begin(); it != timers_.end(); ++it) {
                    if (it->second.deadline <= t && (best == timers_.end() || it->second.deadline < best->second.deadline)) {
                        best = it;
                    }
                }
                if (best == timers_.end()) break;
                if (best->second.deadline > clock_.now) clock_.now = best->second.deadline;
                fn = std::move(best->second.fn);
                timers_.erase(best);
            }
            fn();
        }
        if (t > clock_.now) clock_.now = t;
    }
    void advance(uint64_t ns) { advance_to(clock_.now + ns); }
    size_t pending() const
    {
        std::lock_guard lock(mutex_);
        return timers_.size();
    }
    ManualClock& manual_clock() { return clock_; }

private:
    struct Entry {
        uint64_t deadline = 0;
        van::devices::TimerCallback fn;
    };
    ManualClock clock_;
    mutable std::mutex mutex_;
    std::map<uint64_t, Entry> timers_;
    uint64_t next_id_ = 1;
};

}  // namespace van_test
