// SPDX-License-Identifier: GPL-2.0-or-later
//
// The renderer-independent half of van_gfx: the pipe transport wrapper, the
// waker that delivers renderer-thread events to the guest under the pipe
// lock, the GLProcessPipe and refcount services, and logging. Nothing here
// includes gfxstream, so it builds and is unit tested on every host.
#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

#include "van/devices/android_pipe.h"
#include "van/gfx/van_gfx.h"

namespace van::gfx {

// ---- logging ---------------------------------------------------------------

void set_log_sink(void (*sink)(void*, int, const char*), void* opaque, int min_level);
void gfx_log(int level, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

// ---- pipe transport ----------------------------------------------------------

// Marks the current thread as running a pipe service callback: the pipe lock
// is held, so wakes can go to the transport at once.
class CallbackScope {
public:
    CallbackScope() { ++depth_; }
    ~CallbackScope() { --depth_; }
    CallbackScope(const CallbackScope&) = delete;
    CallbackScope& operator=(const CallbackScope&) = delete;
    static bool active() { return depth_ > 0; }

private:
    static thread_local int depth_;
};

class PipeHost {
public:
    PipeHost() = default;
    explicit PipeHost(const VanGfxPipeHost& host) : h_(host) {}
    bool valid() const
    {
        return h_.add_type && h_.host_close && h_.host_signal_wake && h_.lock && h_.unlock;
    }
    void add_type(const char* name, void* service_opaque, const AndroidPipeFuncs* funcs) const
    {
        h_.add_type(h_.opaque, name, service_opaque, funcs);
    }
    void signal_wake(void* hwpipe, unsigned flags) const { h_.host_signal_wake(hwpipe, flags); }
    void close(void* hwpipe) const { h_.host_close(hwpipe); }
    void lock() const { h_.lock(h_.opaque); }
    void unlock() const { h_.unlock(h_.opaque); }

private:
    VanGfxPipeHost h_{};
};

// Delivers PIPE_WAKE_* and host closes. Inside a service callback (pipe lock
// held by this thread) they go to the transport at once; from any other
// thread (render threads, whose RenderChannel lock may be held) they are
// queued and a waker thread delivers them with the pipe lock taken. A pipe's
// close callback calls forget() under the pipe lock, and the waker takes its
// batch only while holding that lock, so it never delivers to a closed pipe.
class Waker {
public:
    explicit Waker(PipeHost host) : host_(host) {}
    ~Waker();
    Waker(const Waker&) = delete;
    Waker& operator=(const Waker&) = delete;

    void start();
    // Delivers what is queued, then stops the thread; operations posted
    // later are dropped. Waits at most |timeout| in all (the thread may be
    // waiting for the pipe lock); false if the thread did not leave, in
    // which case it is detached and this object must never be destroyed.
    // Never call it with the pipe lock held.
    bool stop(std::chrono::milliseconds timeout);

    // Any thread, any locks except the pipe lock of another thread's
    // callback (none of the renderer's).
    void wake(void* hwpipe, unsigned flags);
    void close_from_host(void* hwpipe);
    // The pipe's close callback, pipe lock held.
    void forget(void* hwpipe);

    size_t pending() const;

private:
    static constexpr unsigned kClose = 1u << 31;
    struct Op {
        void* hwpipe;
        unsigned flags;
    };
    void post(void* hwpipe, unsigned flags);
    void run();

    PipeHost host_;
    mutable std::mutex mu_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;  // a batch was delivered, or the thread left
    std::vector<Op> ops_;
    bool delivering_ = false;
    bool quit_ = false;
    bool running_ = false;
    bool exited_ = true;
    std::thread thread_;
};

// ---- services ------------------------------------------------------------------

// What the GLProcessPipe and refcount services need from the renderer. The
// implementation ignores calls once the renderer is gone.
class RendererHooks {
public:
    virtual void process_created(uint64_t puid) = 0;
    virtual void process_destroyed(uint64_t puid) = 0;
    virtual void color_buffer_unreferenced(uint32_t handle) = 0;

protected:
    ~RendererHooks() = default;
};

// State shared by the three services (their service_opaque).
struct ServiceContext {
    PipeHost host;
    Waker* waker = nullptr;
    RendererHooks* hooks = nullptr;
    // Cleared by teardown: new guest connections are refused.
    std::atomic<bool> accepting{true};
    std::atomic<uint64_t> next_puid{0};
    std::atomic<uint32_t> opengles_pipes{0};
    std::atomic<uint32_t> process_pipes{0};
    std::atomic<uint32_t> refcount_pipes{0};
};

// The guest's GLProcessPipe protocol: it writes the 4-byte confirm code 100,
// then reads its 8-byte process id (puid), which it later passes to
// rcSetPuid on its opengles connections. Closing the pipe (process exit)
// releases the process's renderer objects.
const AndroidPipeFuncs& process_pipe_funcs();

// The guest's refcount protocol: one pipe per gralloc buffer, it writes the
// 4-byte color buffer handle and never reads; closing the pipe drops the
// buffer's last guest reference.
const AndroidPipeFuncs& refcount_pipe_funcs();

}  // namespace van::gfx
