// SPDX-License-Identifier: GPL-2.0-or-later
//
// The GPU gate (gfx/README.md, The GPU gate): while it is closed no new GPU
// work starts in the renderer. gfxstream's threads pass it at the points
// gfx/patches/apple/0003-gpu-gate.patch gives them (Apple hosts), where
// they hold none of its locks: a render thread before it decodes a batch of
// the guest's commands and before it destroys its contexts at its end, the
// post worker before a composition, a process cleanup before its GL objects
// go. The library's own GPU users (the readbacks, the host decoders'
// uploads) are refused while it is closed instead of waiting. close() waits, bounded, until nothing that
// passed the gate is still inside: from then on nothing submits GPU work
// until open().
//
// The post worker goes on while a render thread is inside (that thread may
// wait for the composition it asked for); render threads cannot enter while
// the gate is closed, so once none is inside none comes, and the post worker
// then waits too. No GPU work runs here; this is only the bookkeeping,
// tested without a renderer (gfx-gpu-gate).
#pragma once

#include <array>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace van::gfx {

// Who passes the gate (the patch's kinds 0-3, then the library's own)
enum class GateUser : int {
    RenderBatch = 0,       // a render thread decodes a batch of the guest's commands
    RenderThreadExit = 1,  // a render thread destroys its contexts at its end
    PostWorker = 2,        // gfxstream's post worker runs a command (a composition)
    ProcessCleanup = 3,    // a guest process's GL objects are destroyed
    Host = 4,              // the library's own GPU users: refused while closed
};
inline constexpr int kGateUsers = 5;

class GpuGate {
public:
    using Clock = std::chrono::steady_clock;

    struct Stats {
        bool closed = false;
        uint32_t busy = 0;     // inside now
        uint32_t held = 0;     // waiting at the gate now
        uint64_t closes = 0;   // closes (of an open gate)
        uint64_t refused = 0;  // the library's own users refused while closed
        uint64_t held_total = 0;  // waits at a closed gate so far
    };

    // gfxstream's threads (not GateUser::Host): waits while the gate is
    // closed (the post worker: while it is closed and no other gfxstream
    // user is inside), then counts the caller inside until leave()
    void enter(GateUser who)
    {
        std::unique_lock lock(mu_);
        bool waited = false;
        while (closed_ && !(who == GateUser::PostWorker && others_inside())) {
            if (!waited) {
                waited = true;
                held_total_++;
            }
            held_++;
            cv_.wait(lock);
            held_--;
        }
        busy_[index(who)]++;
    }

    // The library's own GPU users: false (refused, counted) while closed,
    // else inside until leave(GateUser::Host)
    bool try_enter()
    {
        std::lock_guard lock(mu_);
        if (closed_) {
            refused_++;
            return false;
        }
        busy_[index(GateUser::Host)]++;
        return true;
    }

    void leave(GateUser who)
    {
        {
            std::lock_guard lock(mu_);
            if (busy_[index(who)]) busy_[index(who)]--;
        }
        cv_.notify_all();
    }

    struct Closed {
        bool quiet = false;  // nothing was inside any more before the deadline
        uint32_t busy = 0;   // still inside at the deadline
        uint32_t held = 0;   // waiting at the gate
        std::chrono::milliseconds took{0};
    };

    // Closes the gate (once retired: nothing) and waits until nothing is
    // inside, at most until `deadline`. A gate already closed is waited for
    // the same way.
    Closed close(Clock::time_point deadline)
    {
        const auto start = Clock::now();
        std::unique_lock lock(mu_);
        if (retired_) return Closed{true, 0, 0, {}};
        if (!closed_) closes_++;
        closed_ = true;
        const bool quiet = cv_.wait_until(lock, deadline, [this] { return inside() == 0; });
        return Closed{quiet, inside(), held_,
                      std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start)};
    }

    // Opens the gate: the threads waiting at it go on
    void open()
    {
        {
            std::lock_guard lock(mu_);
            closed_ = false;
        }
        cv_.notify_all();
    }

    // Open for good (the renderer stops: its threads must get to their end)
    void retire()
    {
        {
            std::lock_guard lock(mu_);
            retired_ = true;
            closed_ = false;
        }
        cv_.notify_all();
    }

    bool closed() const
    {
        std::lock_guard lock(mu_);
        return closed_;
    }

    Stats stats() const
    {
        std::lock_guard lock(mu_);
        return Stats{closed_, inside(), held_, closes_, refused_, held_total_};
    }

private:
    static size_t index(GateUser who) { return static_cast<size_t>(who); }
    uint32_t inside() const
    {
        uint32_t n = 0;
        for (uint32_t b : busy_) n += b;
        return n;
    }
    // a gfxstream user other than the post worker is inside
    bool others_inside() const
    {
        return busy_[index(GateUser::RenderBatch)] || busy_[index(GateUser::RenderThreadExit)] ||
               busy_[index(GateUser::ProcessCleanup)];
    }

    mutable std::mutex mu_;
    std::condition_variable cv_;
    bool closed_ = false;
    bool retired_ = false;
    std::array<uint32_t, kGateUsers> busy_{};
    uint32_t held_ = 0;
    uint64_t closes_ = 0;
    uint64_t refused_ = 0;
    uint64_t held_total_ = 0;
};

// Enters at construction, leaves at destruction (a gfxstream user)
class GateScope {
public:
    GateScope(GpuGate& gate, GateUser who) : gate_(gate), who_(who) { gate_.enter(who_); }
    ~GateScope() { gate_.leave(who_); }
    GateScope(const GateScope&) = delete;
    GateScope& operator=(const GateScope&) = delete;

private:
    GpuGate& gate_;
    GateUser who_;
};

}  // namespace van::gfx
