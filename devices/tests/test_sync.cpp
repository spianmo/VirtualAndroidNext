// SPDX-License-Identifier: GPL-2.0-or-later
#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/event_loop.h"
#include "van/devices/goldfish/sync.h"
#include "van/devices/irq.h"
#include "van/devices/mmio.h"

using namespace van::devices;
using namespace van::devices::goldfish;
using van_test::FakeGuest;

namespace {

constexpr unsigned kLine = IrqController::kSpiBase + 21;

struct HostCmd {
    uint64_t handle;
    uint64_t hostcmd_handle;
    uint32_t cmd;
    uint32_t time_arg;
};

// The guest side of goldfish_sync.c.
struct GuestDriver {
    GuestDriver(FakeGuest& guest, MmioDevice& device, IrqController& c) : g(guest), dev(device), irqs(c) {}
    FakeGuest& g;
    MmioDevice& dev;
    IrqController& irqs;
    uint64_t hostcmd = 0;
    uint64_t guestcmd = 0;
    std::vector<HostCmd> to_do;  // the driver's 32-entry array
    std::vector<uint64_t> timelines;
    int next_fd = 3;
    bool overflow = false;

    void w(uint32_t off, uint32_t v) { dev.mmio_write(off, 4, v); }
    uint32_t r(uint32_t off) { return static_cast<uint32_t>(dev.mmio_read(off, 4)); }

    bool probe()
    {
        hostcmd = g.alloc(kSyncHostCmdSize, 8);
        guestcmd = g.alloc(kSyncGuestCmdSize, 8);
        w(sync_reg::kBatchCommandAddr, static_cast<uint32_t>(hostcmd));
        w(sync_reg::kBatchCommandAddrHigh, static_cast<uint32_t>(hostcmd >> 32));
        if ((r(sync_reg::kBatchCommandAddr) | (uint64_t{r(sync_reg::kBatchCommandAddrHigh)} << 32)) != hostcmd) {
            return false;
        }
        w(sync_reg::kBatchGuestCommandAddr, static_cast<uint32_t>(guestcmd));
        w(sync_reg::kBatchGuestCommandAddrHigh, static_cast<uint32_t>(guestcmd >> 32));
        if ((r(sync_reg::kBatchGuestCommandAddr) | (uint64_t{r(sync_reg::kBatchGuestCommandAddrHigh)} << 32)) !=
            guestcmd) {
            return false;
        }
        w(sync_reg::kInit, 0);
        return true;
    }

    HostCmd read_hostcmd()
    {
        return HostCmd{g.get<uint64_t>(hostcmd), g.get<uint64_t>(hostcmd + 8), g.get<uint32_t>(hostcmd + 16),
                       g.get<uint32_t>(hostcmd + 20)};
    }

    // goldfish_sync_interrupt_impl(): drain until cmd 0.
    unsigned interrupt()
    {
        unsigned n = 0;
        for (;;) {
            r(sync_reg::kBatchCommand);
            const HostCmd c = read_hostcmd();
            if (c.cmd == 0) break;
            if (to_do.size() == kSyncGuestMaxCommands) overflow = true;
            to_do.push_back(c);
            n++;
        }
        return n;
    }

    void reply(uint32_t cmd, uint64_t handle, uint64_t hostcmd_handle)
    {
        g.put<uint32_t>(hostcmd + 16, cmd);
        g.put<uint64_t>(hostcmd, handle);
        g.put<uint32_t>(hostcmd + 20, 0);
        g.put<uint64_t>(hostcmd + 8, hostcmd_handle);
        w(sync_reg::kBatchCommand, 0);
    }

    // goldfish_sync_work_item_fn().
    void work()
    {
        std::vector<HostCmd> run;
        run.swap(to_do);
        for (const HostCmd& c : run) {
            switch (c.cmd) {
            case sync_cmd::kCreateSyncTimeline:
                timelines.push_back(0xffff000000000000ull + timelines.size());
                reply(sync_cmd::kCreateSyncTimeline, timelines.back(), c.hostcmd_handle);
                break;
            case sync_cmd::kCreateSyncFence:
                reply(sync_cmd::kCreateSyncFence, static_cast<uint64_t>(next_fd++), c.hostcmd_handle);
                break;
            default:
                break;
            }
        }
    }

    // GOLDFISH_SYNC_IOC_QUEUE_WORK.
    void queue_work(uint64_t glsync, uint64_t thread, uint64_t timeline)
    {
        g.put<uint64_t>(guestcmd, sync_cmd::kTriggerHostWait);
        g.put<uint64_t>(guestcmd + 8, glsync);
        g.put<uint64_t>(guestcmd + 16, thread);
        g.put<uint64_t>(guestcmd + 24, timeline);
        w(sync_reg::kBatchGuestCommand, 0);
    }

    // Services interrupts until `done` (bounded).
    template <typename Done>
    bool serve(Done done, int timeout_ms = 5000)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        while (!done()) {
            if (std::chrono::steady_clock::now() > deadline) return false;
            if (irqs.pending(kLine)) {
                interrupt();
                work();
            } else {
                std::this_thread::sleep_for(std::chrono::microseconds(200));
            }
        }
        return true;
    }
};

class ManualClock final : public Clock {
public:
    uint64_t now_ns() const override { return now.load(); }
    std::atomic<uint64_t> now{0};
};

// Waits (bounded) until the line is pending.
bool wait_pending(const IrqController& irqs, int timeout_ms = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (!irqs.pending(kLine)) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

struct Rig {
    FakeGuest g;
    IrqController irqs;
    GoldfishSync dev;
    GuestDriver guest{g, dev, irqs};
    explicit Rig(GoldfishSync::Options o = {}) : dev(g.memory, IrqLine(&irqs, kLine), o)
    {
        irqs.configure(kLine, IrqTrigger::Level);
        irqs.unmask(kLine);
    }
};

}  // namespace

TEST(host_commands_before_probe_are_dropped)
{
    Rig rig;
    CHECK(!rig.dev.guest_ready());
    rig.dev.timeline_inc(5, 1);
    CHECK_EQ(rig.dev.pending_commands(), 0u);
    CHECK_EQ(rig.dev.create_timeline(), 0u);  // fails at once without a guest
    REQUIRE(rig.guest.probe());
    CHECK(rig.dev.guest_ready());
    CHECK(!rig.irqs.pending(kLine));
}

TEST(create_timeline_and_fence_round_trip)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    auto tl = std::async(std::launch::async, [&] { return rig.dev.create_timeline(); });
    CHECK(rig.guest.serve([&] { return tl.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }));
    const uint64_t timeline = tl.get();
    CHECK_EQ(timeline, 0xffff000000000000ull);
    auto fence = std::async(std::launch::async, [&] { return rig.dev.create_fence(timeline, 7); });
    CHECK(rig.guest.serve([&] { return fence.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }));
    CHECK_EQ(fence.get(), 3);
    CHECK(!rig.irqs.pending(kLine));
}

TEST(timeline_inc_reaches_the_guest_in_order)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    rig.dev.timeline_inc(0x1234, 1);
    rig.dev.timeline_inc(0x1234, 2);
    rig.dev.destroy_timeline(0x1234);
    rig.dev.timeline_inc(0, 1);  // null timeline: ignored
    CHECK(rig.irqs.pending(kLine));
    CHECK_EQ(rig.guest.interrupt(), 3u);
    CHECK(!rig.irqs.pending(kLine));  // the cmd-0 read lowered the line
    REQUIRE(rig.guest.to_do.size() == 3);
    CHECK_EQ(rig.guest.to_do[0].cmd, sync_cmd::kSyncTimelineInc);
    CHECK_EQ(rig.guest.to_do[0].handle, 0x1234u);
    CHECK_EQ(rig.guest.to_do[1].time_arg, 2u);
    CHECK_EQ(rig.guest.to_do[2].cmd, sync_cmd::kDestroySyncTimeline);
    CHECK_EQ(rig.guest.to_do[2].hostcmd_handle, 0u);
}

TEST(trigger_host_wait)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    // Without a handler the fence is signalled at once.
    rig.guest.queue_work(0xaaaa, 0xbbbb, 0x1000);
    CHECK_EQ(rig.guest.interrupt(), 1u);
    CHECK_EQ(rig.guest.to_do[0].cmd, sync_cmd::kSyncTimelineInc);
    CHECK_EQ(rig.guest.to_do[0].handle, 0x1000u);
    CHECK_EQ(rig.guest.to_do[0].time_arg, 1u);
    rig.guest.to_do.clear();

    uint64_t got[3] = {};
    rig.dev.register_trigger_wait([&](uint64_t glsync, uint64_t thread, uint64_t timeline) {
        got[0] = glsync;
        got[1] = thread;
        got[2] = timeline;
    });
    rig.guest.queue_work(0x1, 0x2, 0x3);
    CHECK_EQ(got[0], 1u);
    CHECK_EQ(got[1], 2u);
    CHECK_EQ(got[2], 3u);
    CHECK_EQ(rig.dev.pending_commands(), 0u);
}

TEST(bursts_are_capped_at_the_guest_array_size)
{
    HostClock clock;
    EventLoop loop(clock);
    GoldfishSync::Options o;
    o.scheduler = &loop;
    o.reraise_delay_ns = 50 * kNsPerMs;
    Rig rig(o);
    REQUIRE(rig.guest.probe());
    for (int i = 0; i < 40; i++) rig.dev.timeline_inc(0x77, 1);
    CHECK_EQ(rig.guest.interrupt(), 32u);
    CHECK(!rig.guest.overflow);
    CHECK(!rig.irqs.pending(kLine));  // paused
    rig.guest.work();
    REQUIRE(wait_pending(rig.irqs));
    CHECK_EQ(rig.guest.interrupt(), 8u);
    CHECK_EQ(rig.dev.pending_commands(), 0u);
}

TEST(pacing_spans_interrupts_before_the_work_item_runs)
{
    // The guest's IRQ handler appends to to_do[] and only its work item
    // empties it: two interrupts without a work-item run in between must
    // not deliver more than the array holds. A manual clock keeps the
    // window from moving until the test advances it.
    ManualClock clock;
    EventLoop loop(clock);
    GoldfishSync::Options o;
    o.scheduler = &loop;
    o.reraise_delay_ns = 10 * kNsPerMs;
    Rig rig(o);
    REQUIRE(rig.guest.probe());
    for (int i = 0; i < 20; i++) rig.dev.timeline_inc(0x77, 1);
    CHECK_EQ(rig.guest.interrupt(), 20u);
    for (int i = 0; i < 20; i++) rig.dev.timeline_inc(0x77, 1);
    CHECK(rig.irqs.pending(kLine));
    CHECK_EQ(rig.guest.interrupt(), 12u);  // 20 + 12 = the array
    CHECK_EQ(rig.guest.to_do.size(), size_t{kSyncGuestMaxCommands});
    CHECK(!rig.guest.overflow);
    CHECK(!rig.irqs.pending(kLine));  // paused until the window moves
    CHECK_EQ(rig.dev.pending_commands(), 8u);
    CHECK_EQ(rig.guest.interrupt(), 0u);  // a stray interrupt gets command 0
    rig.dev.timeline_inc(0x77, 1);        // queued, the line stays low
    CHECK(!rig.irqs.pending(kLine));
    rig.guest.work();
    clock.now = 10 * kNsPerMs;  // both interrupts leave the window
    REQUIRE(wait_pending(rig.irqs));
    CHECK_EQ(rig.guest.interrupt(), 9u);
    CHECK(!rig.guest.overflow);
    CHECK_EQ(rig.dev.pending_commands(), 0u);
    CHECK(!rig.irqs.pending(kLine));
}

TEST(pacing_window_slides)
{
    // Deliveries leave the window one interrupt at a time.
    ManualClock clock;
    EventLoop loop(clock);
    GoldfishSync::Options o;
    o.scheduler = &loop;
    o.reraise_delay_ns = 10 * kNsPerMs;
    Rig rig(o);
    REQUIRE(rig.guest.probe());
    for (int i = 0; i < 30; i++) rig.dev.timeline_inc(0x77, 1);
    CHECK_EQ(rig.guest.interrupt(), 30u);  // ends at t = 0
    rig.guest.work();
    clock.now = 6 * kNsPerMs;
    for (int i = 0; i < 2; i++) rig.dev.timeline_inc(0x77, 1);
    CHECK_EQ(rig.guest.interrupt(), 2u);  // ends at t = 6 ms; window full
    rig.guest.work();
    for (int i = 0; i < 40; i++) rig.dev.timeline_inc(0x77, 1);
    CHECK_EQ(rig.guest.interrupt(), 0u);  // still full: paused
    clock.now = 10 * kNsPerMs;            // the first 30 leave
    REQUIRE(wait_pending(rig.irqs));
    CHECK_EQ(rig.guest.interrupt(), 30u);  // 2 still in the window
    CHECK(!rig.guest.overflow);
    rig.guest.work();
    clock.now = 16 * kNsPerMs;  // the 2 leave
    REQUIRE(wait_pending(rig.irqs));
    CHECK_EQ(rig.guest.interrupt(), 2u);  // 30 (ended at 10 ms) still count
    CHECK_EQ(rig.dev.pending_commands(), 8u);
    rig.guest.work();
    clock.now = 20 * kNsPerMs;
    REQUIRE(wait_pending(rig.irqs));
    CHECK_EQ(rig.guest.interrupt(), 8u);
    CHECK_EQ(rig.dev.pending_commands(), 0u);
    CHECK(!rig.guest.overflow);
}

TEST(blocking_calls_refuse_vcpu_threads)
{
    Rig rig;
    REQUIRE(rig.guest.probe());
    struct Caller final : MmioDevice {
        GoldfishSync* sync;
        uint64_t result = 1;
        uint64_t mmio_read(uint64_t, unsigned) override { return 0; }
        void mmio_write(uint64_t, unsigned, uint64_t) override { result = sync->create_timeline(); }
    } caller;
    caller.sync = &rig.dev;
    MmioBus bus;
    REQUIRE(bus.add(0x1000, 0x100, caller, "caller"));
    bus.seal();
    const auto start = std::chrono::steady_clock::now();
    bus.write_phys(0x1000, 4, 0);
    CHECK_EQ(caller.result, 0u);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    CHECK_EQ(rig.dev.pending_commands(), 0u);
}

TEST(blocking_calls_refuse_the_scheduler_thread)
{
    // Its reraise timer runs there: a wait there could only time out.
    HostClock clock;
    EventLoop loop(clock);
    GoldfishSync::Options o;
    o.scheduler = &loop;
    Rig rig(o);
    REQUIRE(rig.guest.probe());
    std::promise<uint64_t> result;
    auto got = result.get_future();
    const auto start = std::chrono::steady_clock::now();
    loop.post([&] { result.set_value(rig.dev.create_timeline()); });
    REQUIRE(got.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    CHECK_EQ(got.get(), 0u);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
    CHECK_EQ(rig.dev.pending_commands(), 0u);
    CHECK(!loop.on_scheduler_thread());
}

TEST(blocking_call_while_paused_completes_on_a_host_thread)
{
    // The window is full and the line is down; a host thread's
    // create_timeline() is delivered once the scheduler's timer raises the
    // line again.
    HostClock clock;
    EventLoop loop(clock);
    GoldfishSync::Options o;
    o.scheduler = &loop;
    o.reraise_delay_ns = 20 * kNsPerMs;
    Rig rig(o);
    REQUIRE(rig.guest.probe());
    for (int i = 0; i < 40; i++) rig.dev.timeline_inc(0x77, 1);
    CHECK_EQ(rig.guest.interrupt(), 32u);
    CHECK(!rig.irqs.pending(kLine));  // paused
    rig.guest.work();
    auto tl = std::async(std::launch::async, [&] { return rig.dev.create_timeline(); });
    CHECK(rig.guest.serve([&] { return tl.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }));
    CHECK_EQ(tl.get(), 0xffff000000000000ull);
    CHECK(!rig.guest.overflow);
    CHECK_EQ(rig.dev.pending_commands(), 0u);
}

TEST(reset_and_timeout_fail_waiters)
{
    GoldfishSync::Options o;
    o.reply_timeout_ns = 100 * kNsPerMs;
    Rig rig(o);
    REQUIRE(rig.guest.probe());
    // No guest service: times out.
    CHECK_EQ(rig.dev.create_fence(0x10, 1), -1);
    rig.dev.reset();
    REQUIRE(rig.guest.probe());

    GoldfishSync::Options slow;
    slow.reply_timeout_ns = 10 * kNsPerSec;
    Rig rig2(slow);
    REQUIRE(rig2.guest.probe());
    auto tl = std::async(std::launch::async, [&] { return rig2.dev.create_timeline(); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (rig2.dev.pending_commands() == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE(rig2.dev.pending_commands() == 1);
    rig2.guest.w(sync_reg::kInit, 0);  // re-probe: outstanding replies are void
    CHECK(tl.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
    CHECK_EQ(tl.get(), 0u);
    CHECK_EQ(rig2.dev.pending_commands(), 0u);
}
