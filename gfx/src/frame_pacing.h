// SPDX-License-Identifier: GPL-2.0-or-later
//
// Frame pacing of the library's frame thread (gfx/README.md, Frames): a
// frame is presented only after a guest post, posts that arrive while one
// is presented coalesce into the next, and the last post is always
// presented. No timer: without posts the frame thread sleeps. And the
// choice of the surface a post is blitted into (Apple hosts): never the
// last presented one, never one in use while another is free.
#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <optional>

namespace van::gfx {

class FramePacer {
public:
    // A guest post (gfxstream's FrameReady); any thread
    void post()
    {
        {
            std::lock_guard lock(mu_);
            posted_++;
        }
        cv_.notify_one();
    }

    // The frame thread: waits for a post not yet presented and returns the
    // number of the latest post, or nothing once stopped
    std::optional<uint64_t> wait()
    {
        std::unique_lock lock(mu_);
        cv_.wait(lock, [this] { return quit_ || posted_ != presented_; });
        if (quit_) return std::nullopt;
        return posted_;
    }

    // As wait(), giving up after timeout (nothing then; tests)
    std::optional<uint64_t> wait_for(std::chrono::nanoseconds timeout)
    {
        std::unique_lock lock(mu_);
        if (!cv_.wait_for(lock, timeout, [this] { return quit_ || posted_ != presented_; }) || quit_)
            return std::nullopt;
        return posted_;
    }

    // The frame of post `number` was presented (the posts before it with it)
    void presented(uint64_t number)
    {
        std::lock_guard lock(mu_);
        if (number > presented_) presented_ = number;
        frames_++;
    }

    void stop()
    {
        {
            std::lock_guard lock(mu_);
            quit_ = true;
        }
        cv_.notify_all();
    }

    uint64_t posts() const
    {
        std::lock_guard lock(mu_);
        return posted_;
    }
    // frames presented so far
    uint64_t frames() const
    {
        std::lock_guard lock(mu_);
        return frames_;
    }

private:
    mutable std::mutex mu_;
    std::condition_variable cv_;
    uint64_t posted_ = 0;
    uint64_t presented_ = 0;
    uint64_t frames_ = 0;
    bool quit_ = false;
};

// The surface of count to write the next post into, given the last one
// written (latest; count or more: none yet) and which are in use: the ones
// after latest in turn, the first not in use; when all of them are, the
// one after latest. Never latest itself while count > 1.
template <typename InUse>
unsigned next_surface(unsigned latest, unsigned count, InUse&& in_use)
{
    if (count <= 1) return 0;
    const unsigned start = latest < count ? latest + 1 : 0;
    for (unsigned i = 0; i < count; i++) {
        const unsigned c = (start + i) % count;
        if (c == latest) continue;
        if (!in_use(c)) return c;
    }
    return start % count;
}

}  // namespace van::gfx
