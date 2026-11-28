// SPDX-License-Identifier: GPL-2.0-or-later
//
// The GPU gate's bookkeeping without a renderer (src/gpu_gate.h): no work
// passes a closed gate (a counter stands for the GPU backend), a close waits
// for what is inside and no longer than its deadline, the post worker passes
// while a render thread is inside (it may wait for the post worker's
// composition), the library's own users are refused, an open lets the
// waiting threads go on, rapid closes and opens neither lose nor block a
// thread, and a retired gate never closes again.
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "check.h"
#include "gpu_gate.h"

using namespace std::chrono_literals;
using van::gfx::GateScope;
using van::gfx::GateUser;
using van::gfx::GpuGate;

namespace {

// Waits (bounded) for a condition another thread makes true
template <typename Fn>
bool eventually(Fn&& fn, std::chrono::milliseconds timeout = 2000ms)
{
    const auto end = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < end) {
        if (fn()) return true;
        std::this_thread::sleep_for(1ms);
    }
    return fn();
}

GpuGate::Clock::time_point in(std::chrono::milliseconds ms) { return GpuGate::Clock::now() + ms; }

}  // namespace

TEST(closed_gate_holds_batches)
{
    GpuGate gate;
    std::atomic<int> backend{0};  // "GPU work" done past the gate
    const GpuGate::Closed c = gate.close(in(1000ms));
    CHECK(c.quiet && c.busy == 0);
    CHECK(gate.closed());
    std::vector<std::thread> threads;
    for (GateUser who : {GateUser::RenderBatch, GateUser::RenderThreadExit, GateUser::PostWorker,
                         GateUser::ProcessCleanup}) {
        threads.emplace_back([&gate, &backend, who] {
            GateScope scope(gate, who);
            backend.fetch_add(1);
        });
    }
    CHECK(eventually([&] { return gate.stats().held == 4; }));
    std::this_thread::sleep_for(150ms);
    CHECK(backend.load() == 0);
    CHECK(gate.stats().held_total == 4);
    gate.open();
    CHECK(eventually([&] { return backend.load() == 4; }));
    for (auto& t : threads) t.join();
    CHECK(gate.stats().busy == 0 && gate.stats().held == 0);
}

TEST(close_waits_for_inside)
{
    GpuGate gate;
    std::atomic<bool> release{false};
    std::thread inside([&] {
        GateScope scope(gate, GateUser::RenderBatch);
        while (!release.load()) std::this_thread::sleep_for(1ms);
    });
    CHECK(eventually([&] { return gate.stats().busy == 1; }));
    std::thread releaser([&] {
        std::this_thread::sleep_for(200ms);
        release.store(true);
    });
    const auto t0 = std::chrono::steady_clock::now();
    const GpuGate::Closed c = gate.close(in(3000ms));
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(c.quiet);
    CHECK(c.busy == 0);
    CHECK(took >= 150ms && took < 2500ms);
    inside.join();
    releaser.join();
    gate.open();
}

TEST(close_is_bounded)
{
    GpuGate gate;
    std::atomic<bool> release{false};
    std::thread inside([&] {
        GateScope scope(gate, GateUser::RenderBatch);
        while (!release.load()) std::this_thread::sleep_for(1ms);
    });
    CHECK(eventually([&] { return gate.stats().busy == 1; }));
    const auto t0 = std::chrono::steady_clock::now();
    const GpuGate::Closed c = gate.close(in(100ms));
    const auto took = std::chrono::steady_clock::now() - t0;
    CHECK(!c.quiet);
    CHECK(c.busy == 1);
    CHECK(took >= 90ms && took < 1000ms);
    // still closed: what comes now waits, what was inside finishes
    std::atomic<bool> passed{false};
    std::thread late([&] {
        GateScope scope(gate, GateUser::RenderBatch);
        passed.store(true);
    });
    CHECK(eventually([&] { return gate.stats().held == 1; }));
    release.store(true);
    inside.join();
    CHECK(eventually([&] { return gate.stats().busy == 0; }));
    std::this_thread::sleep_for(50ms);
    CHECK(!passed.load());
    gate.open();
    late.join();
    CHECK(passed.load());
}

TEST(post_worker_passes_while_a_render_thread_is_inside)
{
    GpuGate gate;
    std::atomic<bool> release{false};
    std::atomic<int> composed{0};
    // a render thread inside asks for a composition and waits for it
    std::thread render([&] {
        GateScope scope(gate, GateUser::RenderBatch);
        while (!release.load()) std::this_thread::sleep_for(1ms);
    });
    CHECK(eventually([&] { return gate.stats().busy == 1; }));
    std::thread closer([&] { (void)gate.close(in(3000ms)); });
    CHECK(eventually([&] { return gate.closed(); }));
    std::thread post([&] {
        GateScope scope(gate, GateUser::PostWorker);
        composed.fetch_add(1);
    });
    CHECK(eventually([&] { return composed.load() == 1; }));
    post.join();
    release.store(true);
    render.join();
    closer.join();
    // nothing inside: the post worker waits now
    std::thread post2([&] {
        GateScope scope(gate, GateUser::PostWorker);
        composed.fetch_add(1);
    });
    CHECK(eventually([&] { return gate.stats().held == 1; }));
    std::this_thread::sleep_for(50ms);
    CHECK(composed.load() == 1);
    gate.open();
    post2.join();
    CHECK(composed.load() == 2);
}

TEST(host_users_refused_while_closed)
{
    GpuGate gate;
    CHECK(gate.try_enter());
    gate.leave(GateUser::Host);
    (void)gate.close(in(100ms));
    CHECK(!gate.try_enter());
    CHECK(!gate.try_enter());
    CHECK(gate.stats().refused == 2);
    gate.open();
    CHECK(gate.try_enter());
    // a host user inside is waited for by a close like the others
    std::thread leaver([&] {
        std::this_thread::sleep_for(100ms);
        gate.leave(GateUser::Host);
    });
    const GpuGate::Closed c = gate.close(in(2000ms));
    CHECK(c.quiet);
    leaver.join();
    gate.open();
}

TEST(rapid_closes_and_opens)
{
    GpuGate gate;
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> work{0};
    std::atomic<bool> past_closed{false};
    std::vector<std::thread> users;
    for (int i = 0; i < 4; i++) {
        const GateUser who = i == 3 ? GateUser::PostWorker : GateUser::RenderBatch;
        users.emplace_back([&, who] {
            while (!stop.load()) {
                GateScope scope(gate, who);
                work.fetch_add(1);
            }
        });
    }
    for (int cycle = 0; cycle < 300; cycle++) {
        const GpuGate::Closed c = gate.close(in(2000ms));
        CHECK(c.quiet);
        // closed and quiet: no work passes until the open
        const uint64_t before = work.load();
        std::this_thread::yield();
        if (cycle % 50 == 0) std::this_thread::sleep_for(5ms);
        if (work.load() != before) past_closed.store(true);
        gate.open();
    }
    CHECK(!past_closed.load());
    stop.store(true);
    for (auto& t : users) t.join();
    CHECK(work.load() > 0);
    CHECK(gate.stats().busy == 0 && gate.stats().held == 0);
    CHECK(gate.stats().closes == 300);
}

TEST(retired_gate_stays_open)
{
    GpuGate gate;
    (void)gate.close(in(100ms));
    std::atomic<bool> passed{false};
    std::thread waiting([&] {
        GateScope scope(gate, GateUser::RenderThreadExit);
        passed.store(true);
    });
    CHECK(eventually([&] { return gate.stats().held == 1; }));
    gate.retire();
    waiting.join();
    CHECK(passed.load());
    const GpuGate::Closed c = gate.close(in(100ms));
    CHECK(c.quiet);
    CHECK(!gate.closed());
    CHECK(gate.try_enter());
    gate.leave(GateUser::Host);
}

int main(int argc, char** argv) { return gfx_test::run_all(argc, argv); }
