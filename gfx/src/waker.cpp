// SPDX-License-Identifier: GPL-2.0-or-later
//
// Logging and the waker (services.h).
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>

#include "services.h"

namespace van::gfx {

namespace {

struct LogSink {
    void (*fn)(void*, int, const char*) = nullptr;
    void* opaque = nullptr;
    int min_level = VAN_GFX_LOG_WARNING;
};
LogSink g_log;

}  // namespace

thread_local int CallbackScope::depth_ = 0;

void set_log_sink(void (*sink)(void*, int, const char*), void* opaque, int min_level)
{
    g_log.fn = sink;
    g_log.opaque = opaque;
    g_log.min_level = min_level > 0 ? min_level : VAN_GFX_LOG_WARNING;
}

void gfx_log(int level, const char* fmt, ...)
{
    if (level > g_log.min_level) return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (g_log.fn) {
        g_log.fn(g_log.opaque, level, buf);
        return;
    }
    static const char* const names[] = {"?", "error", "warning", "info", "debug"};
    std::fprintf(stderr, "van_gfx %s: %s\n", names[level >= 1 && level <= 4 ? level : 0], buf);
}

// ---- Waker -------------------------------------------------------------------

Waker::~Waker()
{
    if (!stop(std::chrono::milliseconds(10000))) {
        // The detached thread still uses this object.
        std::fprintf(stderr, "van_gfx: waker thread did not stop within 10 s\n");
        std::abort();
    }
}

void Waker::start()
{
    std::lock_guard lock(mu_);
    if (running_) return;
    quit_ = false;
    exited_ = false;
    running_ = true;
    thread_ = std::thread([this] { run(); });
}

bool Waker::stop(std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    std::unique_lock lock(mu_);
    if (!running_) return true;
    // Queued host closes (channels the renderer stopped) still reach the guest.
    idle_cv_.wait_until(lock, deadline, [this] { return ops_.empty() && !delivering_; });
    quit_ = true;
    ops_.clear();
    cv_.notify_all();
    const bool exited = idle_cv_.wait_until(lock, deadline, [this] { return exited_; });
    running_ = false;
    lock.unlock();
    if (!exited) {
        thread_.detach();
        return false;
    }
    thread_.join();
    return true;
}

void Waker::wake(void* hwpipe, unsigned flags)
{
    flags &= PIPE_WAKE_READ | PIPE_WAKE_WRITE;
    if (!hwpipe || !flags) return;
    if (CallbackScope::active()) {
        host_.signal_wake(hwpipe, flags);
    } else {
        post(hwpipe, flags);
    }
}

void Waker::close_from_host(void* hwpipe)
{
    if (!hwpipe) return;
    if (CallbackScope::active()) {
        host_.close(hwpipe);
    } else {
        post(hwpipe, kClose);
    }
}

void Waker::forget(void* hwpipe)
{
    std::lock_guard lock(mu_);
    std::erase_if(ops_, [hwpipe](const Op& op) { return op.hwpipe == hwpipe; });
}

size_t Waker::pending() const
{
    std::lock_guard lock(mu_);
    return ops_.size();
}

void Waker::post(void* hwpipe, unsigned flags)
{
    std::lock_guard lock(mu_);
    if (!running_ || quit_) return;
    for (Op& op : ops_) {
        if (op.hwpipe == hwpipe) {
            op.flags |= flags;
            return;
        }
    }
    ops_.push_back(Op{hwpipe, flags});
    cv_.notify_one();
}

void Waker::run()
{
    std::unique_lock lock(mu_);
    for (;;) {
        cv_.wait(lock, [this] { return quit_ || !ops_.empty(); });
        if (quit_) break;
        lock.unlock();
        // The batch is taken under the pipe lock: a pipe closed before this
        // point has been forgotten, and none can close until we unlock.
        host_.lock();
        lock.lock();
        std::vector<Op> batch;
        batch.swap(ops_);
        const bool quit = quit_;
        delivering_ = true;
        lock.unlock();
        if (!quit) {
            for (const Op& op : batch) {
                if (const unsigned wake = op.flags & (PIPE_WAKE_READ | PIPE_WAKE_WRITE)) {
                    host_.signal_wake(op.hwpipe, wake);
                }
                if (op.flags & kClose) host_.close(op.hwpipe);
            }
        }
        host_.unlock();
        lock.lock();
        delivering_ = false;
        idle_cv_.notify_all();
    }
    exited_ = true;
    idle_cv_.notify_all();
}

}  // namespace van::gfx
