// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-host-lifecycle: the pieces of the host's lifecycle (roadmap H1)
// that need no kernel: the guest's clock across suspensions of the process,
// pauses of the guest and sleeps of the host's system (guest_clock.h, on host clocks the test
// moves, and on the platform's clocks), the platform timer
// armed again from its own callback (as the host does when a deadline
// armed before a suspension comes early), the vCPU hint's scheduling class
// (vcpu_qos.h), the default vCPUs of a host's cores (kernel_host_platform.h)
// and the working set's file, traces and RAM residency (working_set.h).
#include <sys/mman.h>
#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "check.h"
#include "guest_clock.h"
#include "kernel_host_platform.h"
#include "van/kernel_host.h"
#include "vcpu_qos.h"
#include "working_set.h"

using namespace van::runtime;
using namespace van::runtime::kernel;

namespace {

constexpr uint64_t kMs = 1000000ull;
constexpr uint64_t kS = 1000 * kMs;

std::atomic<uint64_t> g_host{1000 * kS};
uint64_t host_now() { return g_host.load(); }
// the host's continuous clock: the monotonic one and the system's sleep
std::atomic<uint64_t> g_sleep{0};
uint64_t host_continuous() { return g_host.load() + g_sleep.load(); }

// set by whichever thread found the suspension (readers on several threads)
std::atomic<uint64_t> g_suspended_ns{0}, g_suspended_total{0};
std::atomic<int> g_suspended_calls{0}, g_slept_calls{0};
void on_suspended(uint64_t ns, uint64_t total, bool slept)
{
    g_suspended_ns = ns;
    g_suspended_total = total;
    g_suspended_calls++;
    if (slept) g_slept_calls++;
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

TEST(clock_resumed_for_another_run)
{
    // a run, its heartbeat stopped, a pause with no kernel (a stop and a
    // start of the in-process guest) and a sleep of the system in it: the
    // next run's resume() counts neither, later ones as before
    g_host = 7000 * kS;
    g_sleep = 0;
    g_suspended_calls = g_slept_calls = 0;
    GuestClock c(host_now, on_suspended, host_continuous);
    c.resume();  // the first: start()
    g_host += 50 * kMs;
    c.watch();
    g_sleep += 2 * kS;
    g_host += 50 * kMs;
    c.watch();
    CHECK(c.sleeps() == 1 && c.slept() == 2 * kS);
    const uint64_t total = c.suspended();
    // the pause between the runs
    g_host += 30 * kS;
    g_sleep += 3600 * kS;
    c.resume();
    g_host += 50 * kMs;
    const uint64_t t = c.now();
    c.watch();
    CHECK(c.suspensions() == 0);
    CHECK(c.sleeps() == 1);
    CHECK(c.suspended() == total);
    CHECK(g_suspended_calls == 1);
    // the guest's clock went on (the next boot starts from it)
    CHECK(t >= 7000 * kS + 30 * kS);
    // in the next run a sleep and a stop count again
    g_sleep += 5 * kS;
    g_host += 50 * kMs;
    c.watch();
    CHECK(c.sleeps() == 2 && c.slept() == 7 * kS);
    g_host += 10 * kS;
    c.now();
    CHECK(c.suspensions() == 1);
    CHECK(c.suspended() == total + 5 * kS + 10 * kS - GuestClock::kHeartbeat);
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

TEST(clock_counts_the_systems_sleep_as_suspended)
{
    // the host's monotonic clock stops while the system sleeps (Darwin's
    // mach absolute time, Linux's CLOCK_MONOTONIC): no gap, but the
    // continuous clock is ahead by the sleep
    g_host = 5000 * kS;
    g_sleep = 3259 * kS;  // slept before the kernel started: not the guest's
    g_suspended_calls = g_slept_calls = 0;
    GuestClock c(host_now, on_suspended, host_continuous);
    c.start();
    const uint64_t t0 = c.now();
    for (int i = 0; i < 20; i++) {
        g_host += GuestClock::kHeartbeat;
        c.watch();
    }
    CHECK(c.suspended() == 0);
    CHECK(c.sleeps() == 0);
    CHECK(g_suspended_calls == 0);
    // an 8 h sleep of the system (a closed lid, a locked iPhone) while the
    // process ran: the guest's monotonic clock goes on from where it was,
    // its boot and real-time clocks gain the sleep
    g_sleep += 8 * 3600 * kS;
    g_host += 20 * kMs;
    c.watch();
    const uint64_t t1 = c.now();
    CHECK(t1 == t0 + 2 * kS + 20 * kMs);
    CHECK(c.suspensions() == 0);
    CHECK(c.sleeps() == 1);
    CHECK(c.slept() == 8 * 3600 * kS);
    CHECK(c.suspended() == 8 * 3600 * kS);
    CHECK(g_suspended_calls == 1 && g_slept_calls == 1);
    CHECK(g_suspended_ns == 8 * 3600 * kS);
    CHECK(g_suspended_total == c.suspended());
    // deadlines: the host's monotonic clock has no sleep in it to skip
    CHECK(c.to_host(t1 + 30 * kMs) == g_host.load() + 30 * kMs);
    // a stop of the process and a sleep during it: both, once each
    g_host += 600 * kS;
    g_sleep += 3600 * kS;
    c.watch();
    CHECK(c.suspensions() == 1);
    CHECK(c.sleeps() == 2);
    CHECK(c.suspended() == 9 * 3600 * kS + 600 * kS - GuestClock::kHeartbeat);
    CHECK(c.now() == t1 + GuestClock::kHeartbeat);
    CHECK(g_suspended_calls == 3 && g_slept_calls == 2);
    CHECK(g_suspended_total == c.suspended());
    // sleep below kSleep waits until it adds up to that; none is lost
    const uint64_t before = c.suspended();
    g_sleep += GuestClock::kSleep / 2;
    c.watch();
    CHECK(c.suspended() == before);
    g_sleep += GuestClock::kSleep / 2 + kMs;
    c.watch();
    CHECK(c.suspended() == before + GuestClock::kSleep + kMs);
    CHECK(c.sleeps() == 3);
    // now() alone (the vCPU's reads) neither accounts the sleep nor moves
    g_sleep += kS;
    const uint64_t t2 = c.now();
    CHECK(c.suspended() == before + GuestClock::kSleep + kMs);
    c.watch();
    CHECK(c.suspended() == before + GuestClock::kSleep + kMs + kS);
    CHECK(c.now() == t2);
}

TEST(clock_stands_still_while_paused)
{
    // a pause of the guest (every vCPU parked): the monotonic clock stands
    // at the time of the pause and goes on from it; the pause is suspended
    // time (the kernel's boot and real-time clocks gain it), counted once
    // also when the process was suspended in it (an iOS application in the
    // background), and a sleep of the system in it is the sleep's
    g_host = 9000 * kS;
    g_sleep = 0;
    g_suspended_calls = g_slept_calls = 0;
    GuestClock c(host_now, on_suspended, host_continuous);
    c.start();
    g_host += 50 * kMs;
    const uint64_t t0 = c.now();
    CHECK(!c.paused());
    CHECK(c.unpause() == 0);
    c.pause();
    CHECK(c.paused());
    c.pause();  // a second pause() does nothing
    for (int i = 0; i < 10; i++) {
        g_host += 50 * kMs;
        CHECK(c.now() == t0);
    }
    // the process suspended during the pause: no gap is looked for
    g_host += 600 * kS;
    c.watch();
    CHECK(c.now() == t0);
    CHECK(c.suspensions() == 0);
    CHECK(g_suspended_calls == 0);
    CHECK(c.to_host(t0) == 9000 * kS + 50 * kMs);
    const uint64_t ns = c.unpause();
    CHECK(ns == 600 * kS + 500 * kMs);
    CHECK(!c.paused());
    CHECK(c.pauses() == 1 && c.paused_ns() == ns);
    CHECK(c.suspended() == ns);
    CHECK(c.suspensions() == 0);
    // the guest's clock goes on from the time of the pause
    CHECK(c.now() == t0);
    g_host += 30 * kMs;
    CHECK(c.now() == t0 + 30 * kMs);
    // a deadline armed before the pause is that much later in host time
    CHECK(c.to_host(t0 + 30 * kMs) == g_host.load());
    // a pause with a sleep of the system in it: the pause's host time is
    // the monotonic clock's (no sleep in it), the sleep is the sleep's
    c.pause();
    g_host += 5 * kS;
    g_sleep += 3600 * kS;
    const uint64_t second = c.unpause();
    CHECK(second == 5 * kS);
    g_host += 50 * kMs;
    c.watch();
    CHECK(c.sleeps() == 1 && c.slept() == 3600 * kS);
    CHECK(c.suspended() == ns + second + 3600 * kS);
    CHECK(c.pauses() == 2 && c.paused_ns() == ns + second);
    CHECK(c.now() == t0 + 30 * kMs + 50 * kMs);
    // after the pause a suspension of the process counts as before
    g_host += 10 * kS;
    c.now();
    CHECK(c.suspensions() == 1);
    CHECK(c.suspended() == ns + second + 3600 * kS + 10 * kS - GuestClock::kHeartbeat);
}

TEST(clock_paused_while_others_read)
{
    // readers on other threads across pauses: never backwards, and still
    // while paused
    g_host = 11000 * kS;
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
    uint64_t moved_while_paused = 0;
    for (int i = 0; i < 200; i++) {
        c.pause();
        const uint64_t at = c.now();
        g_host += 2 * kS;
        std::this_thread::yield();
        moved_while_paused += c.now() - at;
        c.unpause();
        g_host += kMs;
        std::this_thread::yield();
    }
    stop = true;
    for (auto& r : readers) r.join();
    CHECK(backwards.load() == 0);
    CHECK(moved_while_paused == 0);
    CHECK(c.pauses() == 200);
    CHECK(c.suspensions() == 0);
}

// A reader that looked at the pause flag before the pause and at the host
// clock after it (late meanwhile): the host time it read is not the guest's
namespace {
std::atomic<bool> g_late_reader_in_host{false}, g_late_reader_go{false};
thread_local bool t_late_reader = false;
uint64_t host_late_reader()
{
    if (t_late_reader) {
        t_late_reader = false;
        g_late_reader_in_host = true;
        while (!g_late_reader_go.load()) std::this_thread::yield();
    }
    return g_host.load();
}
}  // namespace

TEST(clock_read_late_across_the_start_of_a_pause)
{
    // the reader enters now() running, and reads the host clock only once
    // the pause began and 2 s of host time went by: it gets the pause's
    // time, and the clock still stands at it
    g_host = 12000 * kS;
    GuestClock c(host_late_reader, on_suspended);
    c.start();
    const uint64_t t0 = c.now();
    uint64_t read = 0;
    std::thread reader([&] {
        t_late_reader = true;
        read = c.now();
    });
    while (!g_late_reader_in_host.load()) std::this_thread::yield();
    c.pause();
    const uint64_t at = c.now();
    g_host += 2 * kS;
    g_late_reader_go = true;
    reader.join();
    CHECK(at == t0);
    CHECK(read == at);
    CHECK(c.now() == at);
    c.unpause();
    CHECK(c.now() == at);
    CHECK(c.paused_ns() == 2 * kS);
    CHECK(c.suspensions() == 0);
}

TEST(clock_on_the_platforms_clocks)
{
    // the platform's continuous clock is the monotonic one plus the
    // system's sleep: never behind it, and level with it while awake
    namespace plat = van::runtime::kernel::platform;
    const auto sleep_so_far = [] {
        const uint64_t a = plat::monotonic_ns(), k = plat::continuous_ns(), b = plat::monotonic_ns();
        CHECK(k >= a);
        return k > b ? k - b : 0;
    };
    const uint64_t s0 = sleep_so_far();
    g_suspended_calls = 0;
    GuestClock c(plat::monotonic_ns, on_suspended, plat::continuous_ns);
    c.start();
    const uint64_t t0 = c.now();
    for (int i = 0; i < 20; i++) {
        usleep(10000);
        c.watch();
    }
    CHECK(c.now() - t0 >= 150 * kMs);
    CHECK(c.suspended() == 0);
    CHECK(c.sleeps() == 0);
    CHECK(g_suspended_calls == 0);
    const uint64_t s1 = sleep_so_far();
    CHECK(s1 + 2 * kMs >= s0 && s1 <= s0 + 2 * kMs);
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

// The default vCPUs of a host's cores (every kind counts): 4 from 4 cores
// up, else 1
TEST(default_vcpus_of_the_host_cores)
{
    namespace plat = van::runtime::kernel::platform;
    CHECK(plat::default_vcpus(1) == 1);
    CHECK(plat::default_vcpus(2) == 1);
    CHECK(plat::default_vcpus(3) == 1);
    CHECK(plat::default_vcpus(4) == 4);   // 4 cores of one kind (a small Linux server)
    CHECK(plat::default_vcpus(6) == 4);   // an iPhone 17 Pro Max: 2 performance, 4 efficiency
    CHECK(plat::default_vcpus(12) == 4);  // an M2 Max: 8 and 4
    CHECK(plat::default_vcpus(20) == 4);  // a 20-core aarch64 server
    CHECK(plat::default_vcpus(0) == 1);
    // this host's, for the log
    const unsigned here = plat::host_cores();
    std::fprintf(stderr, "this host: %u cores, %llu vCPUs by default\n", here,
                 static_cast<unsigned long long>(van_kernel_host_default_vcpus()));
    CHECK(here >= 1);
    CHECK(van_kernel_host_default_vcpus() == (here >= 4 ? 4u : 1u));
}

TEST(working_set_round_trip)
{
    WorkingSetData d;
    d.ram_size = 4ull << 30;
    d.ram_page = 16384;
    d.ram = {{0, 16384}, {65536, 1u << 20}};
    d.disks.push_back(WorkingSetDisk{0, 1898971136, 123456789, "/images/a b/system.img", {{0, 16384}, {32768, 49152}}});
    d.disks.push_back(WorkingSetDisk{4, 101711872, 7, "/images/vendor.img", {}});
    const std::string text = format_working_set(d);
    WorkingSetData e;
    std::string why;
    REQUIRE(parse_working_set(text, e, &why));
    CHECK(e.ram_size == d.ram_size && e.ram_page == d.ram_page);
    REQUIRE(e.ram.size() == 2);
    CHECK(e.ram[1].offset == 65536 && e.ram[1].length == (1u << 20));
    REQUIRE(e.disks.size() == 2);
    CHECK(e.disks[0].path == "/images/a b/system.img");
    CHECK(e.disks[0].mtime_ns == 123456789);
    REQUIRE(e.disks[0].ranges.size() == 2);
    CHECK(e.disks[0].ranges[1].offset == 32768 && e.disks[0].ranges[1].length == 49152);
    CHECK(e.disks[1].slot == 4 && e.disks[1].ranges.empty());
    CHECK(e.ram_bytes() == 16384 + (1u << 20));
    CHECK(e.disk_bytes() == 65536);

    // refused: another format, ranges out of order, past the end, before a disk
    const char* bad[] = {
        "van-working-set 2\nram 1 1\n",
        "van-working-set 1\n",
        "van-working-set 1\nram 65536 4096\nram-range 8192 4096\nram-range 0 4096\n",
        "van-working-set 1\nram 65536 4096\nram-range 0 8192\nram-range 8192 4096\n",
        "van-working-set 1\nram 65536 4096\nram-range 61440 8192\n",
        "van-working-set 1\nram 65536 4096\nrange 0 4096\n",
        "van-working-set 1\nram 65536 4096\ndisk 0 100 0\n",
        "van-working-set 1\nram 65536 4096\nram-range 0 4096",
        "van-working-set 1\nram 65536 4096\nwhat 1\n",
    };
    for (const char* t : bad) {
        WorkingSetData x;
        if (parse_working_set(t, x, &why)) rt_test::fail(__FILE__, __LINE__, std::string("accepted: ") + t);
    }
}

TEST(granule_trace)
{
    GranuleTrace t(10 * GranuleTrace::kGranule + 100);
    CHECK(t.ranges().empty());
    t.mark(0, 1);
    t.mark(GranuleTrace::kGranule - 1, 2);  // two granules
    t.mark(5 * GranuleTrace::kGranule + 7, 3);
    t.mark(10 * GranuleTrace::kGranule + 50, 1000);  // the short last one
    t.mark(11 * GranuleTrace::kGranule, 10);         // past the end
    t.mark(3 * GranuleTrace::kGranule, 0);           // nothing
    const auto r = t.ranges();
    REQUIRE(r.size() == 3);
    CHECK(r[0].offset == 0 && r[0].length == 2 * GranuleTrace::kGranule);
    CHECK(r[1].offset == 5 * GranuleTrace::kGranule && r[1].length == GranuleTrace::kGranule);
    CHECK(r[2].offset == 10 * GranuleTrace::kGranule && r[2].length == 100);
}

TEST(resident_ranges_of_a_mapping)
{
    const uint64_t page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    const uint64_t size = 64 * page;
    auto* p = static_cast<uint8_t*>(mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
    REQUIRE(p != MAP_FAILED);
    for (uint64_t i : {2ull, 3ull, 4ull, 40ull}) p[i * page] = 1;
    const auto r = resident_ranges(p, size, page);
    REQUIRE(r.size() == 2);
    CHECK(r[0].offset == 2 * page && r[0].length == 3 * page);
    CHECK(r[1].offset == 40 * page && r[1].length == page);
    munmap(p, size);
}
