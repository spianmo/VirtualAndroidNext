// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's monotonic clock (the bridge's time_monotonic): the host's
// monotonic clock without the time the host process was suspended (a
// stopped process, App Nap's full stop, an iOS application in the
// background), as a device's monotonic clock stops in suspend to RAM;
// and the time the bridge's time_suspended reports, which the kernel adds
// to its boot and real-time clocks: those suspensions and the host
// system's sleep.
//
// A suspension stops every thread of the process, so it shows as a gap in
// the host clock between two looks at it by any thread: every reader
// looks, and refreshes the last look at most every kRefresh; a heartbeat
// thread looks every kHeartbeat (kernel_host.cpp), so a running process
// never leaves more than about that between two looks. A gap longer than
// kGap is suspended time, less kHeartbeat. The clock never goes backwards
// (a reader whose host time predates an accounted gap gets the highest
// value returned so far).
//
// The host's monotonic clock does not count the system's sleep (Darwin's
// mach absolute time, Linux's CLOCK_MONOTONIC), so a sleep leaves no gap:
// the heartbeat's look (watch()) also reads the host's continuous clock,
// which counts it (mach continuous time, CLOCK_BOOTTIME), and the growth
// of the continuous clock less the monotonic one since start() is the
// system's sleep, accounted in steps of at least kSleep. It is suspended
// time the guest's monotonic clock already leaves out.
//
// A pause of the guest (van_kernel_host_pause(): every vCPU parked) is
// suspended time too, as a device's suspend to RAM is: from pause() the
// clock stands still (no gap is looked for, a reader gets the time of the
// pause, also one that read the host clock after the pause began), and
// unpause() adds the host time since pause() to the gaps
// (offset_), as one known suspension, so the kernel's boot and real-time
// clocks gain it and its monotonic clock does not. A suspension of the
// process during the pause is in that time, not counted again; the
// system's sleep during it is the continuous clock's, as always.
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>

namespace van::runtime::kernel {

class GuestClock {
public:
    static constexpr uint64_t kHeartbeat = 100'000'000ull;  // ns
    static constexpr uint64_t kGap = 1'000'000'000ull;
    static constexpr uint64_t kRefresh = 10'000'000ull;
    // the least growth of the system's sleep accounted, and the most time
    // between the two monotonic reads around a read of the continuous
    // clock (a read of the sleep so far is short of it by at most that)
    static constexpr uint64_t kSleep = 10'000'000ull;
    static constexpr uint64_t kSleepRead = 1'000'000ull;

    // host() gives the host's monotonic time in ns, continuous() its
    // continuous time (nullptr: the system's sleep is not watched);
    // suspended(ns, total, slept) runs after a suspension (slept: a sleep
    // of the system) was accounted, on the thread that found it, outside
    // the clock's lock; total is suspended()
    using HostClock = uint64_t (*)();
    using OnSuspended = void (*)(uint64_t ns, uint64_t total, bool slept);

    explicit GuestClock(HostClock host, OnSuspended on_suspended = nullptr, HostClock continuous = nullptr)
        : host_(host), continuous_(continuous), on_suspended_(on_suspended)
    {
    }

    // From now on a gap is suspended time (until then the clock is the
    // host's), and so is the system's sleep: when the heartbeat starts
    void start()
    {
        if (continuous_) sleep_base_ = sleep_now();
        last_.store(host_(), std::memory_order_release);
        started_.store(true, std::memory_order_release);
    }

    // The heartbeat starts again after a pause in which no kernel ran (the
    // next run of the process): neither the time since the last look nor
    // the system's sleep since is suspended time. start() the first time.
    void resume()
    {
        if (!started_.load(std::memory_order_acquire)) return start();
        std::lock_guard<std::mutex> lock(mutex_);
        if (continuous_) {
            const uint64_t s = sleep_now();
            const uint64_t slept = slept_.load(std::memory_order_relaxed);
            sleep_base_ = s > slept ? s - slept : 0;
        }
        last_.store(host_(), std::memory_order_release);
    }

    // The guest's time stands still from now on (the guest is paused); a
    // second call does nothing
    void pause()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (paused_.load(std::memory_order_relaxed)) return;
        const uint64_t h = host_();
        paused_at_ = h;
        // the time of the pause: what readers get until unpause()
        const uint64_t g = h - offset_.load(std::memory_order_acquire);
        uint64_t f = floor_.load(std::memory_order_relaxed);
        while (g > f && !floor_.compare_exchange_weak(f, g, std::memory_order_relaxed)) {
        }
        paused_.store(true, std::memory_order_release);
    }

    // The pause is over: its host time is suspended time (the guest's
    // clock goes on from the time of the pause); the ns added, 0 when not
    // paused
    uint64_t unpause()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!paused_.load(std::memory_order_relaxed)) return 0;
        const uint64_t h = host_();
        const uint64_t ns = h > paused_at_ ? h - paused_at_ : 0;
        offset_.fetch_add(ns, std::memory_order_acq_rel);
        pauses_.fetch_add(1, std::memory_order_relaxed);
        paused_ns_.fetch_add(ns, std::memory_order_relaxed);
        if (h > last_.load(std::memory_order_relaxed)) last_.store(h, std::memory_order_release);
        paused_.store(false, std::memory_order_release);
        return ns;
    }

    bool paused() const { return paused_.load(std::memory_order_acquire); }
    // pauses that ended and their host time in all (in suspended())
    uint64_t pauses() const { return pauses_.load(std::memory_order_relaxed); }
    uint64_t paused_ns() const { return paused_ns_.load(std::memory_order_relaxed); }

    // The guest's time in ns (any thread)
    uint64_t now()
    {
        // paused: the time of the pause (no gap is a suspension meanwhile)
        if (paused_.load(std::memory_order_acquire)) return floor_.load(std::memory_order_relaxed);
        const uint64_t h = host_();
        // a pause that began before this host time was read (a reader late
        // since its first look): the time of the pause, not one past it
        if (paused_.load(std::memory_order_acquire)) return floor_.load(std::memory_order_relaxed);
        uint64_t last = last_.load(std::memory_order_acquire);
        if (!started_.load(std::memory_order_acquire)) {
            // not watched yet
        } else if (h > last && h - last > kGap) {
            account(h);
        } else if (h > last && h - last > kRefresh) {
            while (h > last && !last_.compare_exchange_weak(last, h, std::memory_order_acq_rel)) {
            }
        }
        const uint64_t g = h - offset_.load(std::memory_order_acquire);
        uint64_t f = floor_.load(std::memory_order_relaxed);
        while (g > f) {
            if (floor_.compare_exchange_weak(f, g, std::memory_order_relaxed)) return g;
        }
        return f;
    }

    // The heartbeat's look: now()'s, and the system's sleep since start()
    void watch()
    {
        now();
        if (!continuous_ || !started_.load(std::memory_order_acquire)) return;
        const uint64_t s = sleep_now();
        uint64_t ns = 0, total = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const uint64_t slept = slept_.load(std::memory_order_relaxed);
            if (s > sleep_base_ && s - sleep_base_ >= slept + kSleep) {
                ns = s - sleep_base_ - slept;
                slept_.store(slept + ns, std::memory_order_release);
                sleeps_.fetch_add(1, std::memory_order_relaxed);
                total = offset_.load(std::memory_order_acquire) + slept + ns;
            }
        }
        if (ns && on_suspended_) on_suspended_(ns, total, true);
    }

    // The host time at which the guest's clock reads guest (a deadline), as
    // far as suspensions are known now (the system's sleep is in neither)
    uint64_t to_host(uint64_t guest) const { return guest + offset_.load(std::memory_order_acquire); }

    // Suspended time so far (ns; the bridge's time_suspended): the gaps
    // the guest's clock left out and the system's sleep; how many gaps,
    // and how many steps of the system's sleep and their total
    uint64_t suspended() const
    {
        return offset_.load(std::memory_order_acquire) + slept_.load(std::memory_order_acquire);
    }
    uint64_t suspensions() const { return suspensions_.load(std::memory_order_relaxed); }
    uint64_t sleeps() const { return sleeps_.load(std::memory_order_relaxed); }
    uint64_t slept() const { return slept_.load(std::memory_order_acquire); }

private:
    void account(uint64_t h)
    {
        uint64_t ns = 0, total = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const uint64_t last = last_.load(std::memory_order_acquire);
            // a pause began meanwhile: its unpause() accounts the time
            if (paused_.load(std::memory_order_relaxed)) return;
            if (h > last && h - last > kGap) {
                ns = h - last - kHeartbeat;
                total = offset_.fetch_add(ns, std::memory_order_acq_rel) + ns + slept_.load(std::memory_order_relaxed);
                suspensions_.fetch_add(1, std::memory_order_relaxed);
            }
            if (h > last) last_.store(h, std::memory_order_release);
        }
        if (ns && on_suspended_) on_suspended_(ns, total, false);
    }

    // The system's sleep so far: the continuous clock less the monotonic
    // one, read between two monotonic reads (short of it by at most the
    // time between them; a few tries for them to be close)
    uint64_t sleep_now() const
    {
        uint64_t c = 0, h = 0;
        for (int tries = 0; tries < 4; tries++) {
            const uint64_t before = host_();
            c = continuous_();
            h = host_();
            if (h - before <= kSleepRead) break;
        }
        return c > h ? c - h : 0;
    }

    HostClock host_;
    HostClock continuous_;
    OnSuspended on_suspended_;
    std::mutex mutex_;
    std::atomic<uint64_t> last_{0};    // host time of the last look
    std::atomic<uint64_t> offset_{0};  // suspended time accounted (gaps)
    std::atomic<uint64_t> floor_{0};   // the highest guest time returned
    std::atomic<uint64_t> suspensions_{0};
    std::atomic<bool> started_{false};
    std::atomic<bool> paused_{false};  // pause() to unpause()
    uint64_t paused_at_ = 0;           // the host time of pause() (mutex_)
    std::atomic<uint64_t> pauses_{0};
    std::atomic<uint64_t> paused_ns_{0};
    uint64_t sleep_base_ = 0;          // the system's sleep at start()
    std::atomic<uint64_t> slept_{0};   // the system's sleep accounted since
    std::atomic<uint64_t> sleeps_{0};
};

}  // namespace van::runtime::kernel
