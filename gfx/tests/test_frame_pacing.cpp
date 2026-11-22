// SPDX-License-Identifier: GPL-2.0-or-later
//
// gfx-frame-pacing: the frame thread's pacing and the surface ring
// (src/frame_pacing.h), without a renderer. A frame only after a post,
// coalesced posts, the last post always presented, nothing while the guest
// posts nothing, a prompt stop; the next surface never the last presented
// one and never one in use while another is free.
#include <atomic>
#include <chrono>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

#include "check.h"
#include "frame_pacing.h"

using namespace std::chrono_literals;
using van::gfx::FramePacer;
using van::gfx::next_surface;

namespace {

// A frame thread as the renderer's: presents what wait() returns and
// records it; `slow` lets posts pile up during each presentation
struct FrameThread {
    FramePacer& pacer;
    std::chrono::milliseconds slow;
    std::vector<uint64_t> presented;
    std::mutex mu;
    std::thread thread;

    FrameThread(FramePacer& p, std::chrono::milliseconds s) : pacer(p), slow(s)
    {
        thread = std::thread([this] {
            while (const auto n = pacer.wait()) {
                std::this_thread::sleep_for(slow);
                {
                    std::lock_guard lock(mu);
                    presented.push_back(*n);
                }
                pacer.presented(*n);
            }
        });
    }
    ~FrameThread()
    {
        pacer.stop();
        thread.join();
    }
    std::vector<uint64_t> frames()
    {
        std::lock_guard lock(mu);
        return presented;
    }
    // waits (bounded) until the frame of post n was presented
    bool reaches(uint64_t n)
    {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard lock(mu);
                if (!presented.empty() && presented.back() >= n) return true;
            }
            std::this_thread::sleep_for(1ms);
        }
        return false;
    }
};

}  // namespace

TEST(no_post_no_frame)
{
    FramePacer p;
    CHECK(!p.wait_for(200ms));
    CHECK(p.posts() == 0);
    FrameThread t(p, 0ms);
    std::this_thread::sleep_for(300ms);
    CHECK(t.frames().empty());
}

TEST(each_post_one_frame)
{
    FramePacer p;
    FrameThread t(p, 0ms);
    for (uint64_t i = 1; i <= 5; i++) {
        p.post();
        REQUIRE(t.reaches(i));
    }
    CHECK((t.frames() == std::vector<uint64_t>{1, 2, 3, 4, 5}));
    // and nothing more while the guest is idle
    std::this_thread::sleep_for(300ms);
    CHECK(t.frames().size() == 5);
}

TEST(posts_coalesce_last_presented)
{
    FramePacer p;
    FrameThread t(p, 50ms);
    for (int i = 0; i < 40; i++) {
        p.post();
        std::this_thread::sleep_for(2ms);
    }
    REQUIRE(t.reaches(40));
    const std::vector<uint64_t> f = t.frames();
    CHECK(f.back() == 40);
    CHECK(f.size() < 40);  // coalesced
    for (size_t i = 1; i < f.size(); i++) CHECK(f[i] > f[i - 1]);
    std::this_thread::sleep_for(200ms);
    CHECK(t.frames().size() == f.size());
}

TEST(wait_returns_latest)
{
    FramePacer p;
    p.post();
    p.post();
    p.post();
    const auto n = p.wait_for(100ms);
    REQUIRE(n);
    CHECK(*n == 3);
    p.presented(3);
    CHECK(!p.wait_for(100ms));
    p.post();
    CHECK(p.wait_for(100ms) == std::optional<uint64_t>(4));
}

TEST(stop_wakes)
{
    FramePacer p;
    std::atomic<bool> ended{false};
    std::thread t([&] {
        while (p.wait()) {
        }
        ended = true;
    });
    std::this_thread::sleep_for(50ms);
    const auto t0 = std::chrono::steady_clock::now();
    p.stop();
    t.join();
    CHECK(ended);
    CHECK(std::chrono::steady_clock::now() - t0 < 1s);
    CHECK(!p.wait_for(10ms));
}

TEST(surface_ring)
{
    auto none = [](unsigned) { return false; };
    // none presented yet: the first one
    CHECK(next_surface(3, 3, none) == 0);
    // round robin after the last presented one
    CHECK(next_surface(0, 3, none) == 1);
    CHECK(next_surface(1, 3, none) == 2);
    CHECK(next_surface(2, 3, none) == 0);
    // never the last presented one while another is free
    for (unsigned latest = 0; latest < 3; latest++) {
        for (unsigned busy = 0; busy < 3; busy++) {
            const unsigned n = next_surface(latest, 3, [&](unsigned c) { return c == busy; });
            CHECK(n != latest);
            if (busy != latest) CHECK(n != busy);
        }
    }
    // in use: skipped
    CHECK(next_surface(0, 3, [](unsigned c) { return c == 1; }) == 2);
    // all but the last presented in use: the one after it all the same
    CHECK(next_surface(0, 3, [](unsigned c) { return c != 0; }) == 1);
    // everything in use
    CHECK(next_surface(2, 3, [](unsigned) { return true; }) == 0);
    // a sequence of posts with the host holding the shown surface: the
    // shown and the last written one are never written
    unsigned latest = 3, shown = 3;
    std::set<unsigned> used;
    for (int i = 0; i < 30; i++) {
        const unsigned n = next_surface(latest, 3, [&](unsigned c) { return c == shown; });
        CHECK(n != latest && n != shown);
        used.insert(n);
        shown = latest;  // the host shows the previous one meanwhile
        latest = n;
    }
    CHECK(used.size() == 3);
    CHECK(next_surface(0, 1, none) == 0);
}

int main(int argc, char** argv) { return gfx_test::run_all(argc, argv); }
