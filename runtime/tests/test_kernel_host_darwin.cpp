// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-kernel-host-darwin: the Darwin platform of the freestanding
// kernel's host (src/kernel_host_platform.h, src/kernel_host_darwin.cpp)
// piece by piece, without a kernel image:
//
// - a kernel package (van_kernel_package() of a few instructions): found by
//   its anchor, the section 16 KiB aligned; its alias in the window runs,
//   is r-x for current and maximum protection and cannot be made writable;
//   mapped again for the same image it stays;
// - the window as place_window() places it: at or above 2^39, or where the
//   task's address space ends at 2^39 (an iPhone) below it, at or above
//   2^38 and 1 GiB aligned; host-page aligned, without access; the iPhone's
//   placement (low) and the end of the user address space for a base;
// - RAM: one memory entry, a second view in the window is the same memory,
//   protection, unmapping back to the reservation, a 4 KiB offset refused
//   by the system, discard reading zero in every view (also where part of
//   the linear mapping is read-only);
// - clocks, the kqueue timer (one shot, periodic, re-armed later, disarmed)
//   and the idle wait on a word (timeout, at once, woken);
// - the signal frame of a fault: pc, FAR, ESR, x0-x30, V registers in, and
//   pc, x0 and V registers out, the platform register untouched;
// - a file mapped above the window (a disk's host window): its contents,
//   read-only, never writable, a shared view of the file that the
//   footprint does not count;
// - RAM faulted in ahead (prefault): resident afterwards, contents
//   unchanged, read-only pages skipped, no second charge in the footprint;
// - the vCPU thread's QoS class for each scheduling class;
// - errno translation, entropy, the executable's path.
//
//   van-runtime-test-kernel-host-darwin <kernel package of tests/kernel_host/text.bin>
#include <fcntl.h>
#include <mach/mach.h>
#include <mach/task_info.h>
#include <mach/vm_map.h>
#include <pthread.h>
#include <pthread/qos.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <climits>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <setjmp.h>
#include <string>
#include <thread>
#include <vector>

#include "kernel_host_platform.h"

namespace plat = van::runtime::kernel::platform;

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                    \
    do {                                                                               \
        if (!(cond)) {                                                                 \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #cond);    \
            g_failures++;                                                              \
        }                                                                              \
    } while (0)

constexpr uint64_t kPage = 16384;
constexpr uint64_t kUserTop = VAN_BRIDGE_USER_TOP_MAX, kTop = 1ull << 48;
constexpr uint64_t kGiB = 1ull << 30;

// A window where the host may place one (van/kernel_bridge.h)
bool placed(uint64_t base, uint64_t size)
{
    return base % kPage == 0 && base + size <= kTop &&
           (base >= kUserTop || (base >= VAN_BRIDGE_USER_TOP_MIN && base % kGiB == 0));
}

// ---- probing an address: did an access fault? ----

sigjmp_buf* g_probe_jmp;

void probe_handler(int, siginfo_t*, void*)
{
    if (g_probe_jmp) siglongjmp(*g_probe_jmp, 1);
}

struct ProbeHandlers {
    struct sigaction old_segv{}, old_bus{};
    ProbeHandlers()
    {
        struct sigaction sa{};
        sa.sa_sigaction = probe_handler;
        sa.sa_flags = SA_SIGINFO;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGSEGV, &sa, &old_segv);
        sigaction(SIGBUS, &sa, &old_bus);
    }
    ~ProbeHandlers()
    {
        sigaction(SIGSEGV, &old_segv, nullptr);
        sigaction(SIGBUS, &old_bus, nullptr);
    }
};

bool faults_on_read(uint64_t addr)
{
    ProbeHandlers h;
    sigjmp_buf jb;
    g_probe_jmp = &jb;
    bool faulted = false;
    if (sigsetjmp(jb, 1) == 0) {
        (void)*reinterpret_cast<volatile uint8_t*>(addr);
    } else {
        faulted = true;
    }
    g_probe_jmp = nullptr;
    return faulted;
}

bool faults_on_write(uint64_t addr)
{
    ProbeHandlers h;
    sigjmp_buf jb;
    g_probe_jmp = &jb;
    bool faulted = false;
    if (sigsetjmp(jb, 1) == 0) {
        *reinterpret_cast<volatile uint8_t*>(addr) = 1;
    } else {
        faulted = true;
    }
    g_probe_jmp = nullptr;
    return faulted;
}

bool region(uint64_t addr, vm_prot_t& cur, vm_prot_t& max)
{
    vm_address_t a = static_cast<vm_address_t>(addr);
    vm_size_t size = 0;
    vm_region_basic_info_data_64_t info{};
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    if (vm_region_64(mach_task_self(), &a, &size, VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&info),
                     &count, &object) != KERN_SUCCESS ||
        a > addr)
        return false;
    cur = info.protection;
    max = info.max_protection;
    return true;
}

// ---- the package and the text alias ----

// tests/kernel_host/text.bin: "mov x0, #42; ret", then "add x0, x0, #1; ret"
// at the start of the second host page
void test_package_and_text(const char* package, uint8_t* window)
{
    plat::ImageData image;
    std::string why;
    CHECK(!plat::open_image("/nonexistent/package.dylib", image, &why) && !why.empty());
    why.clear();
    if (!plat::open_image(package, image, &why)) {
        std::fprintf(stderr, "open_image: %s\n", why.c_str());
        CHECK(false);
        return;
    }
    CHECK(reinterpret_cast<uintptr_t>(image.data) % kPage == 0);
    CHECK(image.size >= 2 * kPage && image.size % kPage == 0);
    uint32_t w0 = 0, w1 = 0;
    std::memcpy(&w0, image.data, 4);
    std::memcpy(&w1, image.data + kPage, 4);
    CHECK(w0 == 0xd2800540u && w1 == 0x91000400u);

    CHECK(plat::map_text(image, window, 2 * kPage, &why));
    vm_prot_t cur = 0, max = 0;
    CHECK(region(reinterpret_cast<uint64_t>(window), cur, max));
    CHECK(cur == (VM_PROT_READ | VM_PROT_EXECUTE) && max == (VM_PROT_READ | VM_PROT_EXECUTE));
    // it runs in place
    auto first = reinterpret_cast<uint64_t (*)()>(window);
    auto second = reinterpret_cast<uint64_t (*)(uint64_t)>(window + kPage);
    CHECK(first() == 42);
    CHECK(second(41) == 42);
    // mapped again for the same image (a reused window): kept, still runs
    // (iOS refuses to replace the executable alias)
    CHECK(plat::map_text(image, window, 2 * kPage, &why));
    CHECK(first() == 42);
    // and never becomes writable
    CHECK(faults_on_write(reinterpret_cast<uint64_t>(window)));
    CHECK(vm_protect(mach_task_self(), reinterpret_cast<vm_address_t>(window), kPage, FALSE,
                     VM_PROT_READ | VM_PROT_WRITE) != KERN_SUCCESS);
    CHECK(plat::protect(reinterpret_cast<uint64_t>(window), kPage, VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE) < 0);
}

// ---- window and RAM ----

void test_window_and_ram(uint8_t* window, uint64_t window_size, uint64_t ram_off, uint64_t ram_size)
{
    const uint64_t base = reinterpret_cast<uint64_t>(window);
    CHECK(placed(base, window_size));
    CHECK(faults_on_read(base + ram_off));

    std::string why;
    CHECK(plat::create_ram(window + ram_off, ram_size, &why));
    auto* linear = reinterpret_cast<volatile uint64_t*>(base + ram_off);
    CHECK(linear[0] == 0);
    linear[0] = 0x1122334455667788ull;
    linear[kPage / 8] = 0x99;

    // a second view of RAM's second host page, after RAM
    const uint64_t view = base + ram_off + ram_size + kPage;
    CHECK(faults_on_read(view));
    CHECK(plat::map_ram(view, kPage, kPage, VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE) == 0);
    auto* alias = reinterpret_cast<volatile uint64_t*>(view);
    CHECK(alias[0] == 0x99);
    alias[1] = 0xabcd;
    CHECK(linear[kPage / 8 + 1] == 0xabcd);

    // protection of the linear mapping, and back
    CHECK(plat::protect(base + ram_off, kPage, VAN_BRIDGE_PROT_READ) == 0);
    CHECK(faults_on_write(base + ram_off));
    CHECK(!faults_on_read(base + ram_off));
    CHECK(plat::protect(base + ram_off, kPage, VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE) == 0);
    CHECK(!faults_on_write(base + ram_off));
    linear[0] = 0x1122334455667788ull;

    // a read-only view
    const uint64_t ro = view + kPage;
    CHECK(plat::map_ram(ro, 0, kPage, VAN_BRIDGE_PROT_READ) == 0);
    CHECK(reinterpret_cast<volatile uint64_t*>(ro)[0] == 0x1122334455667788ull);
    CHECK(faults_on_write(ro));

    // Darwin refuses a mapping at a 4 KiB offset of RAM (the common part
    // refuses it before the platform sees it)
    CHECK(plat::map_ram(ro + kPage, 0x1000, kPage, VAN_BRIDGE_PROT_READ) < 0);

    // unmapped: reserved again, without access; RAM itself unchanged
    CHECK(plat::unmap(view, 2 * kPage) == 0);
    CHECK(faults_on_read(view) && faults_on_read(ro));
    CHECK(linear[kPage / 8] == 0x99);

    // discard: zero in every view
    CHECK(plat::map_ram(view, kPage, kPage, VAN_BRIDGE_PROT_READ) == 0);
    CHECK(alias[0] == 0x99);
    CHECK(plat::discard(base + ram_off + kPage, kPage, kPage) == 0);
    CHECK(linear[kPage / 8] == 0 && linear[kPage / 8 + 1] == 0 && alias[0] == 0);
    CHECK(linear[0] == 0x1122334455667788ull);  // the page before is kept
    linear[kPage / 8] = 7;  // and the discarded page is usable again
    CHECK(alias[0] == 7);
    CHECK(plat::unmap(view, kPage) == 0);

    // discard where part of the linear mapping is read-only (the kernel's
    // mark_rodata_ro() protects RAM's linear mapping): zero all the same,
    // in every view, the protection unchanged
    const auto page = [&](uint64_t i) { return reinterpret_cast<volatile uint64_t*>(base + ram_off + i * kPage); };
    for (uint64_t i = 0; i < 4; i++) page(i)[5] = 0x100 + i;
    CHECK(plat::map_ram(view, kPage, 2 * kPage, VAN_BRIDGE_PROT_READ) == 0);
    CHECK(alias[5] == 0x101 && alias[kPage / 8 + 5] == 0x102);
    CHECK(plat::protect(base + ram_off + kPage, kPage, VAN_BRIDGE_PROT_READ) == 0);
    CHECK(plat::discard(base + ram_off + kPage, kPage, 2 * kPage) == 0);
    CHECK(page(1)[5] == 0 && page(2)[5] == 0 && alias[5] == 0 && alias[kPage / 8 + 5] == 0);
    CHECK(page(0)[5] == 0x100 && page(3)[5] == 0x103);
    CHECK(faults_on_write(base + ram_off + kPage));
    CHECK(plat::protect(base + ram_off + kPage, kPage, VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE) == 0);
    page(1)[5] = 9;
    CHECK(alias[5] == 9);
    CHECK(plat::unmap(view, 2 * kPage) == 0);
}

// ---- clocks, the timer, the idle wait ----

std::atomic<int> g_fired{0};
std::atomic<uint64_t> g_fired_at{0};

void on_expired()
{
    g_fired_at.store(plat::monotonic_ns());
    g_fired.fetch_add(1);
}

bool wait_for(const std::atomic<int>& v, int want, uint64_t ms)
{
    const uint64_t end = plat::monotonic_ns() + ms * 1000000ull;
    while (v.load() < want && plat::monotonic_ns() < end) usleep(200);
    return v.load() >= want;
}

void test_time()
{
    const uint64_t t0 = plat::monotonic_ns();
    usleep(10000);
    const uint64_t t1 = plat::monotonic_ns();
    CHECK(t1 - t0 >= 9000000ull && t1 - t0 < 1000000000ull);
    const uint64_t rt = plat::realtime_ns();
    CHECK(rt > 1700000000ull * 1000000000ull);  // after 2023

    std::string why;
    CHECK(plat::timer_start(on_expired, &why));
    // one shot, 5 ms ahead
    uint64_t now = plat::monotonic_ns();
    plat::timer_set(now + 5000000ull, 0);
    CHECK(wait_for(g_fired, 1, 1000));
    const uint64_t late = g_fired_at.load() - (now + 5000000ull);
    CHECK(g_fired_at.load() >= now + 5000000ull && late < 100000000ull);
    usleep(30000);
    CHECK(g_fired.load() == 1);

    // re-armed later before it expired: fires once, at the later deadline
    now = plat::monotonic_ns();
    plat::timer_set(now + 5000000ull, 0);
    plat::timer_set(now + 40000000ull, 0);
    usleep(20000);
    CHECK(g_fired.load() == 1);
    CHECK(wait_for(g_fired, 2, 1000));
    CHECK(g_fired_at.load() >= now + 40000000ull);
    usleep(20000);
    CHECK(g_fired.load() == 2);

    // periodic, every 2 ms, then disarmed
    now = plat::monotonic_ns();
    plat::timer_set(now + 2000000ull, 2000000ull);
    CHECK(wait_for(g_fired, 12, 2000));
    plat::timer_set(0, 0);
    const int after = g_fired.load();
    CHECK(plat::monotonic_ns() - now >= 18000000ull);
    usleep(30000);
    CHECK(g_fired.load() <= after + 1);  // one may have been on its way
    const int settled = g_fired.load();
    usleep(30000);
    CHECK(g_fired.load() == settled);

    // armed and disarmed before it expires: never fires
    plat::timer_set(plat::monotonic_ns() + 10000000ull, 0);
    plat::timer_set(0, 0);
    usleep(30000);
    CHECK(g_fired.load() == settled);
    plat::timer_stop();

    // the idle wait: its timeout, at once when set, woken by another thread
    std::atomic<uint64_t> word{0};
    uint64_t a = plat::monotonic_ns();
    plat::wait_word(&word, 20000000ull);
    uint64_t waited = plat::monotonic_ns() - a;
    CHECK(waited >= 15000000ull && waited < 500000000ull);
    word.store(1);
    a = plat::monotonic_ns();
    plat::wait_word(&word, 1000000000ull);
    CHECK(plat::monotonic_ns() - a < 100000000ull);
    word.store(0);
    std::thread waker([&] {
        usleep(10000);
        word.store(4);
        plat::wake_word(&word);
    });
    a = plat::monotonic_ns();
    plat::wait_word(&word, 2000000000ull);
    waited = plat::monotonic_ns() - a;
    waker.join();
    CHECK(waited < 1000000000ull);
}

// ---- the signal frame of a fault ----

struct FaultSeen {
    uint64_t pc = 0, addr = 0, esr = 0, x1 = 0, x9 = 0, x29 = 0, sp = 0;
    uint64_t v2_lo = 0;
    bool resumed = false;
    bool platform_read = false;  // fault_read() gave the frame's platform register
    bool platform_kept = false;  // fault_write() left it as it was
};
// The index of the platform register in the register file (by number: it is
// never named)
constexpr int kPlatformRegister = 18;
FaultSeen g_seen;
uint64_t g_fault_target = 0;

void on_fault(int, siginfo_t* si, void* ctx)
{
    van_bridge_fault f{};
    CHECK(plat::fault_pc(ctx) != 0);
    plat::fault_read(ctx, si, f);
    if (f.addr != g_fault_target) {
        signal(SIGSEGV, SIG_DFL);
        signal(SIGBUS, SIG_DFL);
        return;
    }
    g_seen.pc = f.pc;
    g_seen.addr = f.addr;
    g_seen.esr = f.esr;
    g_seen.x1 = f.x[1];
    g_seen.x9 = f.x[9];
    g_seen.x29 = f.x[29];
    g_seen.sp = f.sp;
    g_seen.v2_lo = f.v[2][0];
    // emulate the load: x0 gets a value, v3 a pattern, resume after it
    f.x[0] = 0x5a5a5a5aull;
    f.v[3][0] = 0x0123456789abcdefull;
    f.v[3][1] = 0xfedcba9876543210ull;
    f.pc += 4;
    g_seen.resumed = true;
    // the platform register is the host's: a resumed frame keeps its value
    // whatever the hook's copy says
    const auto* mc = static_cast<const ucontext_t*>(ctx)->uc_mcontext;
    const uint64_t platform = mc->__ss.__x[kPlatformRegister];
    g_seen.platform_read = f.x[kPlatformRegister] == platform;
    f.x[kPlatformRegister] = ~platform;
    plat::fault_write(ctx, f);
    g_seen.platform_kept = mc->__ss.__x[kPlatformRegister] == platform;
}

// Loads from addr with x1 = addr, x9 = 0x9999, v2 = 0x2222 (low half); the
// handler resumes after the load. Returns x0 and v3.
uint64_t faulting_load(uint64_t addr, uint64_t* v3_lo, uint64_t* v3_hi, uint64_t* load_pc)
{
    uint64_t x0 = 0, lo = 0, hi = 0, pc = 0;
    __asm__ volatile(
        "mov x9, #0x9999\n\t"
        "mov x10, #0x2222\n\t"
        "fmov d2, x10\n\t"
        "movi v3.16b, #0\n\t"
        "mov x1, %4\n\t"
        "mov x0, #0\n\t"
        "adr x11, 1f\n\t"
        "1: ldr x0, [x1]\n\t"
        "mov %0, x0\n\t"
        "fmov %1, d3\n\t"
        "mov %2, v3.d[1]\n\t"
        "mov %3, x11\n\t"
        : "=r"(x0), "=r"(lo), "=r"(hi), "=r"(pc)
        : "r"(addr)
        : "x0", "x1", "x9", "x10", "x11", "v2", "v3", "memory");
    *v3_lo = lo;
    *v3_hi = hi;
    *load_pc = pc;
    return x0;
}

void test_fault_frame(uint64_t reserved)
{
    struct sigaction sa{}, old_segv{}, old_bus{};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &old_segv);
    sigaction(SIGBUS, &sa, &old_bus);
    g_fault_target = reserved + 8;
    uint64_t lo = 0, hi = 0, load_pc = 0;
    const uint64_t x0 = faulting_load(g_fault_target, &lo, &hi, &load_pc);
    sigaction(SIGSEGV, &old_segv, nullptr);
    sigaction(SIGBUS, &old_bus, nullptr);
    CHECK(g_seen.resumed);
    CHECK(g_seen.pc == load_pc);
    CHECK(g_seen.addr == g_fault_target);
    CHECK(((g_seen.esr >> 26) & 0x3f) == 0x24);  // a data abort from EL0
    CHECK((g_seen.esr & (1u << 6)) == 0);        // a read
    CHECK(g_seen.x1 == g_fault_target && g_seen.x9 == 0x9999);
    CHECK(g_seen.x29 == reinterpret_cast<uint64_t>(__builtin_frame_address(0)));
    CHECK(g_seen.sp != 0 && g_seen.sp % 16 == 0);
    CHECK(g_seen.v2_lo == 0x2222);
    CHECK(x0 == 0x5a5a5a5aull);
    CHECK(lo == 0x0123456789abcdefull && hi == 0xfedcba9876543210ull);
    CHECK(g_seen.platform_read && g_seen.platform_kept);
}

// ---- host windows, the working set's prefault, QoS ----

uint64_t footprint()
{
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return 0;
    return info.phys_footprint;
}

bool resident(uint64_t addr)
{
    char v = 0;
    return mincore(reinterpret_cast<void*>(addr), kPage, &v) == 0 && (v & MINCORE_INCORE);
}

void test_file_window(uint8_t* window, uint64_t window_size)
{
    // a file of 64 host pages and a bit, every 8 bytes its offset
    // the user's temporary directory (an iOS application has no /tmp)
    char path[PATH_MAX];
    const char* tmp = getenv("TMPDIR");
    std::snprintf(path, sizeof(path), "%s/van-test-window-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    const int fd = mkstemp(path);
    CHECK(fd >= 0);
    if (fd < 0) return;
    // the disk's own descriptor is read-only, as the runtime opens it
    const int rfd = open(path, O_RDONLY);
    unlink(path);
    CHECK(rfd >= 0);
    const uint64_t size = 64 * kPage + 4096;
    std::vector<uint64_t> data(size / 8);
    for (uint64_t i = 0; i < data.size(); i++) data[i] = i * 8;
    CHECK(pwrite(fd, data.data(), size, 0) == static_cast<ssize_t>(size));

    std::string why;
    const uint64_t len = (size + kPage - 1) & ~(kPage - 1);
    const uint64_t lo = reinterpret_cast<uint64_t>(window) + window_size;
    uint8_t* at = plat::reserve_window(len, kPage, lo, kTop, &why);
    CHECK(at && reinterpret_cast<uint64_t>(at) >= lo);
    if (!at || rfd < 0) return;
    CHECK(faults_on_read(reinterpret_cast<uint64_t>(at)));
    const uint64_t before = footprint();
    CHECK(plat::map_file(at, rfd, len, &why));
    const auto* q = reinterpret_cast<const volatile uint64_t*>(at);
    uint64_t sum = 0;
    for (uint64_t i = 0; i < size / 8; i += kPage / 8) sum += q[i];
    CHECK(q[1] == 8 && q[(10 * kPage) / 8 + 3] == 10 * kPage + 24 && q[size / 8 - 1] == size - 8);
    CHECK(sum != 0);
    // a shared view of the file's clean pages: not in the footprint
    CHECK(footprint() < before + 8 * kPage);
    CHECK(faults_on_write(reinterpret_cast<uint64_t>(at)));
    CHECK(mprotect(at, kPage, PROT_READ | PROT_WRITE) != 0);
    // the file seen through it as it changes (pwrite through the other descriptor)
    const uint64_t v = 0xfeed;
    CHECK(pwrite(fd, &v, 8, 5 * kPage) == 8);
    CHECK(q[(5 * kPage) / 8] == 0xfeed);
    close(rfd);
    close(fd);
}

// The iPhone's placement (low: below 2^39 where there is room, at or
// above 2^38, 1 GiB aligned) and the end of the user address space
void test_placement()
{
    CHECK(plat::user_top(1ull << 41) == kUserTop);
    CHECK(plat::user_top(kUserTop) == kUserTop);
    CHECK(plat::user_top(0x7000000000ull) == 0x7000000000ull);
    CHECK(plat::user_top(0x7000004000ull) == 0x7000000000ull);
    std::string why;
    uint8_t* low = plat::place_window(4 * kPage, kPage, true, &why);
    CHECK(low != nullptr);
    if (!low) {
        std::fprintf(stderr, "no low window: %s\n", why.c_str());
        return;
    }
    const uint64_t b = reinterpret_cast<uint64_t>(low);
    std::fprintf(stderr, "a low window at %p\n", static_cast<void*>(low));
    CHECK(b >= VAN_BRIDGE_USER_TOP_MIN && b % kGiB == 0 && b + 4 * kPage <= kTop);
    CHECK(faults_on_read(b));
}

void test_prefault(uint8_t* window, uint64_t window_size)
{
    // RAM as the host makes it (one memory entry), four untouched host
    // pages of it at the end of the window, the second read-only
    memory_object_size_t size = 4 * kPage;
    mach_port_t entry = MACH_PORT_NULL;
    CHECK(mach_make_memory_entry_64(mach_task_self(), &size, 0, MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
                                    &entry, MACH_PORT_NULL) == KERN_SUCCESS);
    vm_address_t a = reinterpret_cast<vm_address_t>(window) + window_size - 8 * kPage;
    CHECK(vm_map(mach_task_self(), &a, 4 * kPage, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, entry, 0, FALSE,
                 VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE) == KERN_SUCCESS);
    const uint64_t base = a;
    reinterpret_cast<volatile uint64_t*>(base)[0] = 0x4242;
    CHECK(!resident(base + 2 * kPage) && !resident(base + 3 * kPage));
    CHECK(plat::protect(base + kPage, kPage, VAN_BRIDGE_PROT_READ) == 0);
    const uint64_t before = footprint();
    plat::prefault(base, 4 * kPage);
    CHECK(resident(base + 2 * kPage) && resident(base + 3 * kPage));
    CHECK(reinterpret_cast<volatile uint64_t*>(base)[0] == 0x4242);
    CHECK(reinterpret_cast<volatile uint64_t*>(base + 2 * kPage)[0] == 0);
    // the pages once (no second view charged)
    CHECK(footprint() <= before + 4 * kPage);
    CHECK(faults_on_write(base + kPage));
    CHECK(!faults_on_write(base + 2 * kPage));
    CHECK(plat::unmap(base, 4 * kPage) == 0);
    mach_port_deallocate(mach_task_self(), entry);
}

void test_qos()
{
    using van::runtime::kernel::VcpuQos;
    std::thread t([] {
        const struct {
            VcpuQos q;
            qos_class_t want;
        } cases[] = {
            {VcpuQos::UserInteractive, QOS_CLASS_USER_INTERACTIVE}, {VcpuQos::Background, QOS_CLASS_BACKGROUND},
            {VcpuQos::UserInitiated, QOS_CLASS_USER_INITIATED},     {VcpuQos::Utility, QOS_CLASS_UTILITY},
            {VcpuQos::Default, QOS_CLASS_DEFAULT},
        };
        for (const auto& c : cases) {
            plat::set_thread_qos(c.q);
            qos_class_t got = QOS_CLASS_UNSPECIFIED;
            int rel = 0;
            pthread_get_qos_class_np(pthread_self(), &got, &rel);
            CHECK(got == c.want);
        }
    });
    t.join();
}

// ---- the rest ----

void test_misc()
{
    CHECK(plat::linux_errno(EINVAL) == 22 && plat::linux_errno(ENOMEM) == 12 && plat::linux_errno(ENOSYS) == 38 &&
          plat::linux_errno(EPROTO) == 71 && plat::linux_errno(EAGAIN) == plat::kEIO);
    CHECK(plat::system_page() == kPage);
    uint8_t buf[64] = {};
    CHECK(plat::random_bytes(buf, sizeof(buf)) == static_cast<int64_t>(sizeof(buf)));
    int nonzero = 0;
    for (uint8_t b : buf) nonzero += b != 0;
    CHECK(nonzero > 32);
    const std::string self = plat::self_executable();
    struct stat st{};
    CHECK(!self.empty() && self[0] == '/' && stat(self.c_str(), &st) == 0);
    char* stack = plat::make_stack(64 << 10);
    CHECK(stack && reinterpret_cast<uintptr_t>(stack) % 16 == 0);
    if (stack) {
        stack[-1] = 1;  // the top is usable
        CHECK(faults_on_write(reinterpret_cast<uint64_t>(stack) - (64 << 10) - 1));  // the guard below
    }
}

}  // namespace

// VAN_TEST_MAIN: the name of this entry point where the test is part of a
// library (tools/spikes/ios-host-check: VanHostCheck.framework)
#ifndef VAN_TEST_MAIN
#define VAN_TEST_MAIN main
#endif
int VAN_TEST_MAIN(int argc, char** argv);
int VAN_TEST_MAIN(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: van-runtime-test-kernel-host-darwin <kernel package>\n");
        return 2;
    }
    // [0, 2 pages) text, [2, 6) RAM, the rest a kernel virtual area
    const uint64_t window_size = 64 * kPage, ram_off = 2 * kPage, ram_size = 4 * kPage;
    std::string why;
    uint8_t* window = plat::place_window(window_size, kPage, false, &why);
    if (window) {
        std::fprintf(stderr, "the window at %p; the user address space ends at 0x%llx\n", static_cast<void*>(window),
                     static_cast<unsigned long long>(plat::user_top(reinterpret_cast<uint64_t>(window))));
    } else {
        // (no room from 2^38 up) a failure; the other checks still run, on
        // a window anywhere
        std::fprintf(stderr, "FAIL: %s; the other checks on a window anywhere\n", why.c_str());
        g_failures++;
        vm_address_t a = 0;
        if (vm_map(mach_task_self(), &a, window_size, kPage - 1, VM_FLAGS_ANYWHERE, MEMORY_OBJECT_NULL, 0, FALSE,
                   VM_PROT_NONE, VM_PROT_NONE, VM_INHERIT_NONE) != KERN_SUCCESS) {
            std::fprintf(stderr, "FAIL: no reservation anywhere\n");
            return 1;
        }
        window = reinterpret_cast<uint8_t*>(a);
    }
    test_package_and_text(argv[1], window);
    test_window_and_ram(window, window_size, ram_off, ram_size);
    test_prefault(window, window_size);
    test_file_window(window, window_size);
    test_placement();
    test_qos();
    test_time();
    test_fault_frame(reinterpret_cast<uint64_t>(window) + window_size - kPage);
    test_misc();
    if (g_failures) {
        std::fprintf(stderr, "FAIL: %d checks\n", g_failures);
        return 1;
    }
    std::fprintf(stderr, "ok\n");
    return 0;
}
