// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-host-lifecycle: the pieces of the host's lifecycle (roadmap H1)
// that need no kernel: the guest's clock across suspensions of the process
// (guest_clock.h, on a host clock the test moves), the platform timer
// armed again from its own callback (as the host does when a deadline
// armed before a suspension comes early) and the vCPU hint's scheduling
// class (vcpu_qos.h).
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "guest_clock.h"
#include "kernel_host_platform.h"
#include "vcpu_qos.h"

using namespace van::runtime::kernel;

namespace {

constexpr uint64_t kMs = 1000000ull;
constexpr uint64_t kS = 1000 * kMs;

std::atomic<uint64_t> g_host{1000 * kS};
uint64_t host_now() { return g_host.load(); }

uint64_t g_suspended_ns = 0, g_suspended_total = 0;
int g_suspended_calls = 0;
void on_suspended(uint64_t ns, uint64_t total)
{
    g_suspended_ns = ns;
    g_suspended_total = total;
    g_suspended_calls++;
}

}  // namespace

TEST(clock_is_the_host_clock_while_running)
{
    g_host = 1000 * kS;
    GuestClock c(host_now, on_suspended);
    c.start();
    const uint64_t t0 = c.now();
    CHECK(t0 == 1000 * kS);
    // a running process: looks every heartbeat (and more often)
    for (int i = 0; i < 100; i++) {
        g_host += 50 * kMs;
        CHECK(c.now() == t0 + static_cast<uint64_t>(i + 1) * 50 * kMs);
    }
    CHECK(c.suspended() == 0);
    CHECK(c.suspensions() == 0);
    // a gap at the limit is no suspension
    g_host += GuestClock::kGap;
    CHECK(c.now() == t0 + 5 * kS + GuestClock::kGap);
    CHECK(c.suspensions() == 0);
}

TEST(clock_leaves_out_a_suspension)
{
    g_host = 2000 * kS;
    g_suspended_calls = 0;
    GuestClock c(host_now, on_suspended);
    c.start();
    const uint64_t t0 = c.now();
    g_host += 50 * kMs;
    CHECK(c.now() == t0 + 50 * kMs);
    // stopped for 10 minutes: the guest sees one heartbeat's worth
    g_host += 600 * kS;
    const uint64_t t1 = c.now();
    CHECK(t1 == t0 + 50 * kMs + GuestClock::kHeartbeat);
    CHECK(c.suspensions() == 1);
    CHECK(c.suspended() == 600 * kS - GuestClock::kHeartbeat);
    CHECK(g_suspended_calls == 1);
    CHECK(g_suspended_ns == 600 * kS - GuestClock::kHeartbeat);
    CHECK(g_suspended_total == g_suspended_ns);
    // running again: the host's pace
    g_host += 30 * kMs;
    CHECK(c.now() == t1 + 30 * kMs);
    // a deadline set now is the host's time plus what was left out
    CHECK(c.to_host(t1 + 30 * kMs) == g_host.load());
    // a second suspension adds up
    g_host += 5 * kS;
    c.now();
    CHECK(c.suspensions() == 2);
    CHECK(c.suspended() == 605 * kS - 2 * GuestClock::kHeartbeat);
    CHECK(g_suspended_total == c.suspended());
}

TEST(clock_ignores_gaps_before_start)
{
    g_host = 3000 * kS;
    GuestClock c(host_now, on_suspended);
    g_host += 30 * kS;  // the kernel is loaded: not watched yet
    CHECK(c.now() == 3030 * kS);
    c.start();
    g_host += 10 * kMs;
    CHECK(c.now() == 3030 * kS + 10 * kMs);
    CHECK(c.suspensions() == 0);
}

TEST(clock_never_goes_backwards)
{
    // threads that read the host clock before a suspension was accounted
    // and the offset after it get the highest value returned so far
    g_host = 4000 * kS;
    GuestClock c(host_now, on_suspended);
    c.start();
    std::atomic<bool> stop{false};
    std::atomic<int> backwards{0};
    std::vector<std::thread> readers;
    for (int t = 0; t < 4; t++) {
        readers.emplace_back([&] {
            uint64_t last = 0;
            while (!stop.load()) {
                const uint64_t v = c.now();
                if (v < last) backwards++;
                last = v;
            }
        });
    }
    for (int i = 0; i < 2000; i++) {
        g_host += (i % 50 == 49) ? 3 * kS : 1 * kMs;
        std::this_thread::yield();
    }
    stop = true;
    for (auto& r : readers) r.join();
    CHECK(backwards.load() == 0);
    CHECK(c.suspensions() >= 1);
}

namespace timer_rearm {
std::atomic<int> calls{0};
void expired()
{
    // the first expiry arms the timer again, from the timer's thread
    if (calls.fetch_add(1) == 0)
        van::runtime::kernel::platform::timer_set(van::runtime::kernel::platform::monotonic_ns() + 5 * kMs, 0);
}
}  // namespace timer_rearm

TEST(timer_armed_again_from_its_callback)
{
    namespace plat = van::runtime::kernel::platform;
    std::string why;
    REQUIRE(plat::timer_start(timer_rearm::expired, &why));
    plat::timer_set(plat::monotonic_ns() + 5 * kMs, 0);
    const uint64_t end = plat::monotonic_ns() + kS;
    while (timer_rearm::calls.load() < 2 && plat::monotonic_ns() < end) usleep(1000);
    CHECK(timer_rearm::calls.load() == 2);
    plat::timer_set(0, 0);
    plat::timer_stop();
}

TEST(qos_of_hints)
{
    using P = std::uint64_t;
    constexpr P normal = VAN_BRIDGE_HINT_POLICY_NORMAL, batch = VAN_BRIDGE_HINT_POLICY_BATCH,
                idle = VAN_BRIDGE_HINT_POLICY_IDLE, rt = VAN_BRIDGE_HINT_POLICY_RT;
    constexpr P none = VAN_BRIDGE_HINT_CPUSET_NONE, top = VAN_BRIDGE_HINT_CPUSET_TOP_APP,
                fg = VAN_BRIDGE_HINT_CPUSET_FOREGROUND, bg = VAN_BRIDGE_HINT_CPUSET_BACKGROUND,
                sysbg = VAN_BRIDGE_HINT_CPUSET_SYSTEM_BACKGROUND, restricted = VAN_BRIDGE_HINT_CPUSET_RESTRICTED;
    struct Case {
        uint64_t hint;
        VcpuQos qos;
    };
    const Case cases[] = {
        // nothing to run: an interrupt that wakes the vCPU is handled at once
        {VAN_BRIDGE_HINT_IDLE, VcpuQos::UserInitiated},
        // real time, whatever its nice value and cpuset
        {vcpu_hint(0, rt, none), VcpuQos::UserInteractive},
        {vcpu_hint(10, rt, bg), VcpuQos::UserInteractive},
        // SCHED_IDLE and nice 19
        {vcpu_hint(0, idle, top), VcpuQos::Background},
        {vcpu_hint(19, normal, none), VcpuQos::Background},
        {vcpu_hint(19, normal, top), VcpuQos::Background},
        // background cpusets: utility, unless audio or display priority
        {vcpu_hint(0, normal, bg), VcpuQos::Utility},
        {vcpu_hint(10, normal, sysbg), VcpuQos::Utility},
        {vcpu_hint(-2, normal, restricted), VcpuQos::Utility},
        {vcpu_hint(-4, normal, bg), VcpuQos::UserInitiated},
        {vcpu_hint(-16, normal, sysbg), VcpuQos::UserInitiated},
        // display and audio priorities (Android's -4, -8, -16, -19)
        {vcpu_hint(-4, normal, none), VcpuQos::UserInteractive},
        {vcpu_hint(-8, normal, fg), VcpuQos::UserInteractive},
        {vcpu_hint(-19, batch, none), VcpuQos::UserInteractive},
        // the foreground application
        {vcpu_hint(0, normal, top), VcpuQos::UserInteractive},
        {vcpu_hint(-2, normal, top), VcpuQos::UserInteractive},
        {vcpu_hint(5, normal, top), VcpuQos::UserInitiated},
        {vcpu_hint(10, normal, top), VcpuQos::Utility},
        // foreground cpuset and negative nice values
        {vcpu_hint(0, normal, fg), VcpuQos::UserInitiated},
        {vcpu_hint(-2, normal, none), VcpuQos::UserInitiated},
        {vcpu_hint(10, normal, fg), VcpuQos::Utility},
        // the rest: default, utility from nice 10
        {vcpu_hint(0, normal, none), VcpuQos::Default},
        {vcpu_hint(0, normal, none, true), VcpuQos::Default},
        {vcpu_hint(5, batch, none), VcpuQos::Default},
        {vcpu_hint(10, normal, none), VcpuQos::Utility},
        {vcpu_hint(18, normal, none), VcpuQos::Utility},
        {vcpu_hint(-20, normal, none, true), VcpuQos::UserInteractive},
    };
    for (const auto& c : cases) {
        if (vcpu_qos_for_hint(c.hint) != c.qos)
            rt_test::fail(__FILE__, __LINE__,
                          "hint 0x" + std::to_string(c.hint) + ": " + vcpu_qos_name(vcpu_qos_for_hint(c.hint)) +
                              ", want " + vcpu_qos_name(c.qos));
    }
    // the hint's fields as the kernel packs them (arch/um/os-bridge/hint.c)
    CHECK(vcpu_hint(-20, normal, none) == 0);
    CHECK(vcpu_hint(19, normal, none) == 39);
    CHECK(vcpu_hint(0, rt, top) == (20 | (3ull << 8) | (1ull << 12)));
}

