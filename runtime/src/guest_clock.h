// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest's monotonic clock (the bridge's time_monotonic): the host's
// monotonic clock without the time the host process was suspended (a
// stopped process, App Nap's full stop, an iOS application in the
// background), as a device's monotonic clock stops in suspend to RAM.
//
// A suspension stops every thread of the process, so it shows as a gap in
// the host clock between two looks at it by any thread: every reader
// looks, and refreshes the last look at most every kRefresh; a heartbeat
// thread looks every kHeartbeat (kernel_host.cpp), so a running process
// never leaves more than about that between two looks. A gap longer than
// kGap is suspended time, less kHeartbeat. The clock never goes backwards
// (a reader whose host time predates an accounted gap gets the highest
// value returned so far).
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

    // host() gives the host's monotonic time in ns; suspended(ns, total)
    // runs after a suspension was accounted, on the thread that found it,
    // outside the clock's lock
    using HostClock = uint64_t (*)();
    using OnSuspended = void (*)(uint64_t ns, uint64_t total);

    explicit GuestClock(HostClock host, OnSuspended on_suspended = nullptr)
        : host_(host), on_suspended_(on_suspended)
    {
    }

    // From now on a gap is suspended time (until then the clock is the
    // host's): when the heartbeat starts
    void start()
    {
        last_.store(host_(), std::memory_order_release);
        started_.store(true, std::memory_order_release);
    }

    // The guest's time in ns (any thread)
    uint64_t now()
    {
        const uint64_t h = host_();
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

    // The host time at which the guest's clock reads guest (a deadline), as
    // far as suspensions are known now
    uint64_t to_host(uint64_t guest) const { return guest + offset_.load(std::memory_order_acquire); }

    // Host time left out so far (ns), and how many suspensions
    uint64_t suspended() const { return offset_.load(std::memory_order_acquire); }
    uint64_t suspensions() const { return suspensions_.load(std::memory_order_relaxed); }

private:
    void account(uint64_t h)
    {
        uint64_t ns = 0, total = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            const uint64_t last = last_.load(std::memory_order_acquire);
            if (h > last && h - last > kGap) {
                ns = h - last - kHeartbeat;
                total = offset_.fetch_add(ns, std::memory_order_acq_rel) + ns;
                suspensions_.fetch_add(1, std::memory_order_relaxed);
            }
            if (h > last) last_.store(h, std::memory_order_release);
        }
        if (ns && on_suspended_) on_suspended_(ns, total);
    }

    HostClock host_;
    OnSuspended on_suspended_;
    std::mutex mutex_;
    std::atomic<uint64_t> last_{0};    // host time of the last look
    std::atomic<uint64_t> offset_{0};  // suspended time accounted
    std::atomic<uint64_t> floor_{0};   // the highest guest time returned
    std::atomic<uint64_t> suspensions_{0};
    std::atomic<bool> started_{false};
};

}  // namespace van::runtime::kernel
