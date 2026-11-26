// SPDX-License-Identifier: GPL-2.0-or-later
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <vector>

#include "check.h"
#include "van/devices/clock.h"
#include "van/devices/event_loop.h"

using namespace van::devices;

namespace {

// Waits (bounded) until pred() holds.
template <typename Pred>
bool eventually(Pred pred, int timeout_ms = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!pred()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

class ManualClock final : public Clock {
public:
    uint64_t now_ns() const override { return now.load(); }
    std::atomic<uint64_t> now{0};
};

}  // namespace

TEST(host_clock_is_monotonic)
{
    HostClock c;
    const uint64_t a = c.now_ns();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
    const uint64_t b = c.now_ns();
    CHECK(b > a);
    CHECK(b - a >= 1'000'000u);
}

TEST(tasks_run_in_order_on_the_loop_thread)
{
    HostClock clock;
    EventLoop loop(clock);
    std::mutex m;
    std::vector<int> order;
    std::atomic<bool> on_thread{true};
    for (int i = 0; i < 100; i++) {
        loop.post([&, i] {
            on_thread = on_thread && loop.on_loop_thread();
            std::lock_guard lock(m);
            order.push_back(i);
        });
    }
    CHECK(eventually([&] {
        std::lock_guard lock(m);
        return order.size() == 100;
    }));
    for (int i = 0; i < 100; i++) CHECK_EQ(order[static_cast<size_t>(i)], i);
    CHECK(on_thread.load());
    CHECK(!loop.on_loop_thread());
}

TEST(timers_fire_in_deadline_order_and_cancel)
{
    ManualClock clock;
    EventLoop loop(clock);
    std::mutex m;
    std::vector<int> fired;
    auto push = [&](int v) {
        std::lock_guard lock(m);
        fired.push_back(v);
    };
    loop.schedule_at(300, [&] { push(3); });
    loop.schedule_at(100, [&] { push(1); });
    const uint64_t cancelled = loop.schedule_at(200, [&] { push(2); });
    CHECK(loop.cancel(cancelled));
    CHECK(!loop.cancel(cancelled));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    {
        std::lock_guard lock(m);
        CHECK(fired.empty());  // the manual clock has not moved
    }
    clock.now = 1000;
    CHECK(eventually([&] {
        std::lock_guard lock(m);
        return fired.size() == 2;
    }));
    CHECK_EQ(fired[0], 1);
    CHECK_EQ(fired[1], 3);
}

TEST(timer_rearm_disarm_and_cancel_waits)
{
    HostClock clock;
    EventLoop loop(clock);
    std::atomic<int> count{0};
    {
        Timer t(&loop, [&] { count++; });
        CHECK(t.usable());
        t.arm_after(1'000'000'000);  // far away
        CHECK(t.armed());
        t.arm_after(1'000'000);      // replaces the first expiry
        CHECK(eventually([&] { return count.load() == 1; }));
        CHECK(eventually([&] { return !t.armed(); }));
        // Disarming an expiry that is not due yet: it never fires. (The
        // deadline is far away so a descheduled test thread cannot race it.)
        t.arm_after(10 * kNsPerSec);
        t.disarm();
        CHECK(!t.armed());
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        CHECK_EQ(count.load(), 1);
    }
    // A callback running while the Timer is destroyed completes first.
    std::atomic<bool> started{false};
    std::atomic<bool> finished{false};
    {
        Timer t(&loop, [&] {
            started = true;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            finished = true;
        });
        t.arm_after(0);
        CHECK(eventually([&] { return started.load(); }));
    }
    CHECK(finished.load());
}

TEST(timer_without_scheduler_is_inert)
{
    Timer t(nullptr, [] {});
    CHECK(!t.usable());
    t.arm_after(1);
    CHECK(!t.armed());
    t.cancel();
}

TEST(pause_holds_tasks_and_timers_until_resume)
{
    ManualClock clock;
    EventLoop loop(clock);
    std::atomic<int> ran{0};
    std::atomic<bool> fired{false};
    // a task that runs while the pause is asked for completes
    std::atomic<bool> in_task{false}, release{false};
    loop.post([&] {
        in_task = true;
        while (!release) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        ran++;
    });
    CHECK(eventually([&] { return in_task.load(); }));
    loop.pause();
    CHECK(loop.paused());
    loop.pause();  // idempotent
    release = true;
    CHECK(eventually([&] { return ran.load() == 1; }));
    CHECK(loop.runs() == 1);
    // held: posts and a due timer wait
    for (int i = 0; i < 10; i++) loop.post([&] { ran++; });
    loop.schedule_at(5, [&] { fired = true; });
    clock.now = 1000;
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    CHECK(ran.load() == 1);
    CHECK(!fired.load());
    CHECK(loop.runs() == 1);
    // the resume runs what was kept, the due timer included
    loop.resume();
    CHECK(!loop.paused());
    CHECK(eventually([&] { return ran.load() == 11 && fired.load(); }));
    CHECK(eventually([&] { return loop.runs() == 12; }));
    // a held loop still stops (its work is dropped)
    loop.pause();
    std::atomic<bool> late{false};
    loop.post([&] { late = true; });
    loop.stop();
    CHECK(!late.load());
}

TEST(stop_drops_pending_work)
{
    HostClock clock;
    std::atomic<int> ran{0};
    EventLoop loop(clock);
    loop.schedule_at(clock.now_ns() + 60'000'000'000ull, [&] { ran++; });
    loop.stop();
    loop.post([&] { ran++; });  // after stop: dropped
    loop.stop();                // idempotent
    CHECK_EQ(ran.load(), 0);
}

namespace {

// Counts how many captures of it are alive.
struct Token {
    explicit Token(std::atomic<int>& n) : alive(n) { alive++; }
    Token(const Token& o) : alive(o.alive) { alive++; }
    ~Token() { alive--; }
    std::atomic<int>& alive;
};

}  // namespace

TEST(stop_destroys_dropped_tasks)
{
    // Executor contract: a task the loop will not run is destroyed, never
    // kept alive, including one posted after stop().
    HostClock clock;
    std::atomic<int> alive{0};
    std::atomic<int> ran{0};
    std::atomic<bool> release{false};
    EventLoop loop(clock);
    loop.post([&] {
        while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(1));
    });
    {
        Token t(alive);
        loop.post([t, &ran] { ran++; });
        loop.schedule_at(clock.now_ns() + 60 * kNsPerSec, [t, &ran] { ran++; });
    }
    CHECK_EQ(alive.load(), 2);
    std::thread stopper([&] { loop.stop(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    release = true;
    stopper.join();
    CHECK_EQ(alive.load(), 0);
    CHECK_EQ(ran.load(), 0);
    {
        Token t(alive);
        loop.post([t, &ran] { ran++; });
    }
    CHECK_EQ(alive.load(), 0);
}

TEST(deferred_start_runs_earlier_work_after_start)
{
    HostClock clock;
    std::atomic<int> ran{0};
    std::atomic<bool> on_loop{false};
    EventLoop loop(clock, "deferred", EventLoop::Start::Later);
    CHECK(!loop.started());
    loop.post([&] {
        on_loop = loop.on_loop_thread();
        ran++;
    });
    loop.schedule_at(clock.now_ns(), [&] { ran++; });
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_EQ(ran.load(), 0);
    loop.start();
    loop.start();  // no-op
    CHECK(loop.started());
    CHECK(eventually([&] { return ran.load() == 2; }));
    CHECK(on_loop.load());
    loop.stop();
}

TEST(deferred_loop_that_never_starts_destroys_its_work)
{
    HostClock clock;
    std::atomic<int> alive{0};
    std::atomic<int> ran{0};
    {
        EventLoop loop(clock, "never", EventLoop::Start::Later);
        {
            Token t(alive);
            loop.post([t, &ran] { ran++; });
            loop.schedule_at(clock.now_ns(), [t, &ran] { ran++; });
        }
        CHECK_EQ(alive.load(), 2);
        loop.stop();
        CHECK_EQ(alive.load(), 0);
        loop.start();  // stopped: stays stopped
        CHECK(!loop.started());
    }
    CHECK_EQ(ran.load(), 0);
}
