// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host of the freestanding kernel (van/kernel_host.h), the part every
// host shares: the bridge table's slots (van/kernel_bridge.h) with their
// host-page checks and counts, the engine, the device runtime, the vCPU
// thread and the handler of synchronous faults in kernel code. The kernel
// runs on a vCPU thread of its own; the timer and the device runtime's
// threads raise interrupts as bits in the pending word and wake the vCPU
// (its idle wait, the engine's pending bit for a run). A watchdog thread
// reports a vCPU that stopped taking them (a stall).
//
// The guest's monotonic clock leaves out the time the host process was
// suspended (guest_clock.h; a heartbeat thread watches for gaps), the
// timer's deadlines are on that clock, and the kernel learns what was left
// out and how long the host's system slept, which the host's monotonic
// clock leaves out (time_suspended, VAN_BRIDGE_PENDING_RESUMED). The vCPU's hints set
// its thread's scheduling class (vcpu_qos.h). Read-only files (the disks
// of the runtime's host windows) are mapped in the files area after RAM,
// which the kernel reserves (KernelServices); its size is the option
// file's read-only disks, found before the window is made.
//
// What differs between hosts is kernel_host_platform.h's: on Linux the
// text is mapped from the image file and RAM is a shared memory file
// (kernel_host_linux.cpp); on Darwin the text is an alias of the signed
// section of a kernel package and RAM a memory entry
// (kernel_host_darwin.cpp). With a host page size of 16 KiB every map,
// unmap, protect and discard is refused unless it is in whole 16 KiB
// pages, as an Apple host requires.
//
// A run ends with the device runtime stopped and destroyed and the
// window's RAM freed, so the kernel may run again in the process (an
// in-process reboot, a boot after a stop): the window is reused when the
// layout is the same, with RAM made anew and the image's writable segments
// placed again; the engine and its vCPU stay, the kernel's address spaces
// go. A stop request makes the vCPU leave
// the kernel at its next idle wait, engine run or timer change (a jump back
// to the vCPU thread's start: none of those holds a host lock).
#include "van/kernel_host.h"

#include <dlfcn.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "guest_clock.h"
#include "kernel_host_platform.h"
#include "kernel_image.h"
#include "vcpu_qos.h"
#include "van/engine.h"
#include "van/kernel_bridge.h"
#include "van/runtime/config.h"
#include "van/runtime/runtime.h"
#include "van/um_host.h"

extern "C" void van_call_on_stack(void* arg, void (*fn)(void*), void* top);

namespace van::runtime::kernel {
namespace {

namespace plat = platform;

static_assert(sizeof(van_cpu_state) == VAN_BRIDGE_CPU_SIZE);
static_assert(offsetof(van_cpu_state, sp) == VAN_BRIDGE_CPU_SP);
static_assert(offsetof(van_cpu_state, pc) == VAN_BRIDGE_CPU_PC);
static_assert(offsetof(van_cpu_state, pstate) == VAN_BRIDGE_CPU_PSTATE);
static_assert(offsetof(van_cpu_state, tpidr_el0) == VAN_BRIDGE_CPU_TPIDR);
static_assert(offsetof(van_cpu_state, tpidrro_el0) == VAN_BRIDGE_CPU_TPIDRRO);
static_assert(offsetof(van_cpu_state, v) == VAN_BRIDGE_CPU_V);
static_assert(offsetof(van_cpu_state, fpsr) == VAN_BRIDGE_CPU_FPSR);
static_assert(offsetof(van_cpu_state, fpcr) == VAN_BRIDGE_CPU_FPCR);
static_assert(VAN_EXIT_SYSCALL == VAN_BRIDGE_EXIT_SYSCALL);
static_assert(VAN_EXIT_PAGE_FAULT == VAN_BRIDGE_EXIT_PAGE_FAULT);
static_assert(VAN_EXIT_UNDEFINED == VAN_BRIDGE_EXIT_UNDEFINED);
static_assert(VAN_EXIT_BREAKPOINT == VAN_BRIDGE_EXIT_BREAKPOINT);
static_assert(VAN_EXIT_ALIGNMENT == VAN_BRIDGE_EXIT_ALIGNMENT);
static_assert(VAN_EXIT_PC_ALIGNMENT == VAN_BRIDGE_EXIT_PC_ALIGNMENT);
static_assert(VAN_EXIT_IRQ == VAN_BRIDGE_EXIT_IRQ);
static_assert(VAN_EXIT_STOP == VAN_BRIDGE_EXIT_STOP);
static_assert(VAN_EXIT_BUDGET == VAN_BRIDGE_EXIT_BUDGET);
static_assert(VAN_EXIT_SP_ALIGNMENT == VAN_BRIDGE_EXIT_SP_ALIGNMENT);
static_assert(VAN_EXIT_F_UNIMPLEMENTED == VAN_BRIDGE_EXIT_F_UNIMPLEMENTED);
static_assert(VAN_ACCESS_READ == VAN_BRIDGE_ACCESS_READ && VAN_ACCESS_WRITE == VAN_BRIDGE_ACCESS_WRITE &&
              VAN_ACCESS_EXEC == VAN_BRIDGE_ACCESS_EXEC);
static_assert(VAN_PROT_READ == VAN_BRIDGE_PROT_READ && VAN_PROT_WRITE == VAN_BRIDGE_PROT_WRITE &&
              VAN_PROT_EXEC == VAN_BRIDGE_PROT_EXEC);
static_assert(VAN_UM_PROT_READ == VAN_BRIDGE_PROT_READ && VAN_UM_PROT_WRITE == VAN_BRIDGE_PROT_WRITE &&
              VAN_UM_PROT_EXEC == VAN_BRIDGE_PROT_EXEC);
static_assert(std::atomic<uint64_t>::is_always_lock_free && sizeof(std::atomic<uint64_t>) == 8);
// read by the fault handler
static_assert(std::atomic<pthread_t>::is_always_lock_free && std::atomic<bool>::is_always_lock_free);

constexpr uint64_t kDefaultVmalloc = 4ull << 30;
// The kernel's user address space is [0, 2^39): its own addresses lie
// above it, and its page tables reach 2^48.
constexpr uint64_t kUserTop = 1ull << 39;
constexpr uint64_t kWindowTop = 1ull << 48;
constexpr size_t kVcpuStack = 8u << 20;
constexpr size_t kEngineStack = 512u << 10;
constexpr size_t kDeviceStack = 1u << 20;
constexpr size_t kSignalStack = 256u << 10;

// The process's one kernel host
struct Host {
    // the window
    uint8_t* base = nullptr;
    uint64_t window_size = 0;
    // the files area [ram_end, files_end) and its next free byte
    uint64_t files_end = 0;
    uint64_t files_next = 0;
    std::mutex files_lock;
    uint64_t host_page = 0;
    uint64_t text_end = 0;
    uint64_t mem_start = 0;
    uint64_t ram_end = 0;
    uint64_t entry = 0;  // link address of van_kernel_entry
    plat::ImageData image;

    van_bridge bridge{};
    std::atomic<uint64_t> pending{0};
    std::string cmdline;
    std::vector<uint8_t> initrd;

    // the engine
    van_engine* engine = nullptr;
    van_cpu* cpu = nullptr;
    van_aspace* selected = nullptr;
    van_bridge_translate_fn translate = nullptr;
    char* engine_stack = nullptr;
    std::atomic<bool> in_guest{false};

    // the device models' stack
    char* device_stack = nullptr;
    bool on_device_stack = false;

    std::atomic<van_bridge_fault_fn> fault_hook{nullptr};
    pthread_t vcpu_thread{};  // pthread_create()'s, for the join only
    // The vCPU thread as it recorded itself before it installed the fault
    // handler: pthread_create() may store its thread only after the thread
    // runs (Darwin), so the handler never reads vcpu_thread
    std::atomic<pthread_t> vcpu_self{};
    std::atomic<bool> vcpu_known{false};

    // the window calls (mem_*) the kernel made, and how many were refused
    std::atomic<uint64_t> maps{0}, unmaps{0}, protects{0}, discards{0}, refused{0};

    // what the stall watchdog watches: the times the pending word went
    // from zero to nonzero, the vCPU's beats (the clock, the timer, the
    // idle wait, the end of an engine run) and the guest pc of the run in
    // progress; its threshold (0: no watchdog) and its findings
    std::atomic<uint64_t> raises{0}, beats{0}, run_pc{0};
    std::atomic<bool> entered{false};  // the vCPU called the kernel's entry
    uint64_t stall_ns = 0;
    std::atomic<uint64_t> stalls{0}, stall_pc{~0ull};

    // the vCPU's hint and the scheduling class of its thread (set from the
    // hints unless qos_map is off)
    std::atomic<uint64_t> hint{~0ull}, qos_changes{0};
    int qos = -1;
    bool qos_map = true;
    // guest time in each class (VcpuQos order) up to the last change
    std::atomic<uint64_t> qos_ns[5]{};
    std::atomic<uint64_t> qos_since{0};
    std::atomic<int> qos_now{-1};

    // the timer's deadline and period on the guest's clock (0: disarmed)
    std::mutex timer_lock;
    uint64_t timer_deadline = 0, timer_period = 0;

    // the window's layout beyond RAM, for a later run in the process, and
    // whether its RAM exists (from a load to the end of the run)
    uint64_t layout_files = 0, layout_vmalloc = 0;
    bool ram_live = false;
    // the kernel's address spaces (only the vCPU changes the list; the
    // ones left are destroyed when its run ends)
    std::vector<van_aspace*> aspaces;
    // the log sink (options): null for standard error
    void (*log)(void*, const char*, uint64_t) = nullptr;
    void* log_opaque = nullptr;
    // a run in progress, a stop asked for, and where the vCPU leaves the
    // kernel to (vcpu_main's; only the vCPU reads it)
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    sigjmp_buf leave;
    bool can_leave = false;
    // the timer and heartbeat threads, started by the first run
    bool threads_started = false;
};

Host g_host;

// A sign of life of the vCPU (only the vCPU thread calls it)
void beat() { g_host.beats.store(g_host.beats.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }

void set_error(char* error, uint64_t size, const char* what)
{
    if (error && size) std::snprintf(error, size, "%s", what);
}

// ---- interrupts ----

void wake_vcpu()
{
    if (g_host.cpu) van_cpu_post(g_host.cpu, VAN_PENDING_IRQ);
    plat::wake_word(&g_host.pending);
}

void raise(uint64_t bits)
{
    if (g_host.pending.fetch_or(bits, std::memory_order_acq_rel) == 0)
        g_host.raises.fetch_add(1, std::memory_order_relaxed);
    wake_vcpu();
}

void kick_from_devices(void*) { raise(VAN_BRIDGE_PENDING_DEVICE); }

void log_text(const char* text, uint64_t len);
void leave_if_stopping();

// ---- the guest's clock ----

void on_suspended(uint64_t ns, uint64_t total, bool slept)
{
    char line[160];
    const int len = std::snprintf(line, sizeof(line),
                                  slept ? "van-kernel: the host's system slept for %llu ms (%llu ms in all)\n"
                                        : "van-kernel: the host was suspended for %llu ms (%llu ms in all)\n",
                                  static_cast<unsigned long long>(ns / 1000000ull),
                                  static_cast<unsigned long long>(total / 1000000ull));
    if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    raise(VAN_BRIDGE_PENDING_RESUMED);
}

GuestClock g_clock(plat::monotonic_ns, on_suspended, plat::continuous_ns);

// Looks at the clock every GuestClock::kHeartbeat, so that a gap in it is a
// suspension of the process, and at the system's sleep
struct Heartbeat {
    std::mutex lock;
    std::condition_variable cv;
    bool stop = false;
    std::thread thread;
};

Heartbeat g_heartbeat;

void heartbeat_start()
{
    // a run before this one: its stop to this start is no suspension
    g_clock.resume();
    {
        std::lock_guard<std::mutex> lock(g_heartbeat.lock);
        g_heartbeat.stop = false;
    }
    g_heartbeat.thread = van::runtime::start_host_thread([] {
        // ahead of the guest's work: a late look would be a suspension
        plat::set_thread_qos(VcpuQos::UserInitiated);
        std::unique_lock<std::mutex> lock(g_heartbeat.lock);
        while (!g_heartbeat.stop) {
            g_heartbeat.cv.wait_for(lock, std::chrono::nanoseconds(GuestClock::kHeartbeat));
            g_clock.watch();
        }
    });
}

void heartbeat_stop()
{
    {
        std::lock_guard<std::mutex> lock(g_heartbeat.lock);
        g_heartbeat.stop = true;
    }
    g_heartbeat.cv.notify_all();
    if (g_heartbeat.thread.joinable()) g_heartbeat.thread.join();
}

// The platform timer's deadline passed (on its thread). A one-shot
// deadline the guest's clock has not reached was armed before a
// suspension: armed again on the host time it has now.
void timer_expired()
{
    {
        std::lock_guard<std::mutex> lock(g_host.timer_lock);
        if (g_host.timer_deadline && !g_host.timer_period) {
            if (g_clock.now() < g_host.timer_deadline) {
                plat::timer_set(g_clock.to_host(g_host.timer_deadline), 0);
                return;
            }
            g_host.timer_deadline = 0;
        }
    }
    uint64_t bits = VAN_BRIDGE_PENDING_TIMER;
    if (g_host.in_guest.load(std::memory_order_acquire)) bits |= VAN_BRIDGE_PENDING_TIMER_USER;
    raise(bits);
}

// ---- window and memory ----

bool aligned(uint64_t v) { return (v & (g_host.host_page - 1)) == 0; }

uint64_t addr_of(uint64_t phys) { return reinterpret_cast<uint64_t>(g_host.base) + phys; }

// [addr, addr + len) inside [lo, hi) of the window, in whole host pages
bool in_window(uint64_t addr, uint64_t len, uint64_t lo, uint64_t hi)
{
    return aligned(addr) && aligned(len) && len && addr >= addr_of(lo) && addr <= addr_of(hi) &&
           addr_of(hi) - addr >= len;
}

// The first refusals are logged one by one, every one is counted: a kernel
// that keeps to the bridge's rules makes none.
constexpr uint64_t kRefusalsLogged = 16;

int64_t refuse(const char* call, uint64_t a, uint64_t b, uint64_t c = 0, uint64_t d = 0)
{
    const uint64_t n = g_host.refused.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= kRefusalsLogged) {
        char line[256];
        const int len = std::snprintf(
            line, sizeof(line),
            "van-kernel: refused %s(0x%llx, 0x%llx, 0x%llx, 0x%llx): not whole %llu-byte host pages in its "
            "range%s\n",
            call, static_cast<unsigned long long>(a), static_cast<unsigned long long>(b),
            static_cast<unsigned long long>(c), static_cast<unsigned long long>(d),
            static_cast<unsigned long long>(g_host.host_page),
            n == kRefusalsLogged ? " (further refusals are only counted)" : "");
        if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    }
    return -plat::kEINVAL;
}

int64_t mem_map(uint64_t addr, uint64_t phys, uint64_t len, uint64_t prot)
{
    g_host.maps.fetch_add(1, std::memory_order_relaxed);
    if ((prot & ~(VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE)) || !aligned(phys) ||
        !in_window(addr, len, g_host.ram_end, g_host.window_size) || phys < g_host.mem_start ||
        phys > g_host.ram_end || g_host.ram_end - phys < len)
        return refuse("mem_map", addr, phys, len, prot);
    return plat::map_ram(addr, phys - g_host.mem_start, len, prot);
}

int64_t mem_unmap(uint64_t addr, uint64_t len)
{
    g_host.unmaps.fetch_add(1, std::memory_order_relaxed);
    if (!in_window(addr, len, g_host.ram_end, g_host.window_size)) return refuse("mem_unmap", addr, len);
    return plat::unmap(addr, len);
}

int64_t mem_protect(uint64_t addr, uint64_t len, uint64_t prot)
{
    g_host.protects.fetch_add(1, std::memory_order_relaxed);
    if ((prot & ~(VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE)) ||
        !in_window(addr, len, g_host.mem_start, g_host.window_size))
        return refuse("mem_protect", addr, len, prot);
    return plat::protect(addr, len, prot);
}

int64_t mem_discard(uint64_t phys, uint64_t len)
{
    g_host.discards.fetch_add(1, std::memory_order_relaxed);
    if (!aligned(phys) || !aligned(len) || !len || phys < g_host.mem_start || phys > g_host.ram_end ||
        g_host.ram_end - phys < len)
        return refuse("mem_discard", phys, len);
    return plat::discard(addr_of(phys), phys - g_host.mem_start, len);
}

// ---- time ----

uint64_t time_monotonic()
{
    beat();
    return g_clock.now();
}

uint64_t time_realtime() { return plat::realtime_ns(); }

uint64_t time_suspended() { return g_clock.suspended(); }

void timer_set(uint64_t deadline, uint64_t period)
{
    leave_if_stopping();
    beat();
    std::lock_guard<std::mutex> lock(g_host.timer_lock);
    g_host.timer_deadline = deadline;
    g_host.timer_period = deadline ? period : 0;
    plat::timer_set(deadline ? g_clock.to_host(deadline) : 0, g_host.timer_period);
}

void idle_wait(uint64_t deadline)
{
    leave_if_stopping();
    beat();
    uint64_t wait = 1000000000ull;
    if (deadline) {
        const uint64_t now = g_clock.now();
        if (deadline <= now) return;
        wait = std::min(wait, deadline - now);
    }
    if (g_host.pending.load(std::memory_order_acquire)) return;
    plat::wait_word(&g_host.pending, wait);
    leave_if_stopping();
}

// ---- log, entropy, the end ----

void write_all(int fd, const char* text, uint64_t len)
{
    while (len) {
        const ssize_t n = ::write(fd, text, len);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        text += n;
        len -= static_cast<uint64_t>(n);
    }
}

void log_text(const char* text, uint64_t len)
{
    if (g_host.log) g_host.log(g_host.log_opaque, text, len);
    else write_all(2, text, len);
}

// A stop request: the vCPU leaves the kernel here (the callers hold no
// host lock and are never in the fault handler), back to vcpu_main
void leave_if_stopping()
{
    if (g_host.can_leave && g_host.stop_requested.load(std::memory_order_acquire)) siglongjmp(g_host.leave, 1);
}

int64_t random_bytes(void* buf, uint64_t len) { return plat::random_bytes(buf, len); }

void fatal(const char* reason, uint64_t len)
{
    static const char prefix[] = "van-kernel: fatal: ";
    write_all(2, prefix, sizeof(prefix) - 1);
    write_all(2, reason, len);
    abort();
}

// ---- the engine ----

int page_translate(void* ctx, uint64_t va, uint32_t access, van_page* page)
{
    void* host = nullptr;
    uint64_t prot = 0;
    if (g_host.translate(ctx, va, access, &host, &prot)) return -1;
    page->host = host;
    page->prot = static_cast<uint32_t>(prot);
    return 0;
}

const van_mmu_ops kMmuOps = {page_translate};

// Once per run; the engine and its vCPU of an earlier run in the process
// stay (the run left no address space)
int64_t engine_init(van_bridge_translate_fn translate)
{
    if (g_host.translate || !translate) return -plat::kEINVAL;
    g_host.translate = translate;
    if (!g_host.engine) g_host.engine = van_engine_create(nullptr);
    if (!g_host.engine) return -plat::kENOMEM;
    if (!g_host.cpu) g_host.cpu = van_cpu_create(g_host.engine);
    if (!g_host.engine_stack) g_host.engine_stack = plat::make_stack(kEngineStack);
    if (!g_host.cpu || !g_host.engine_stack) return -plat::kENOMEM;
    return 0;
}

void* engine_aspace_create(void* mm)
{
    van_aspace* as = van_aspace_create(g_host.engine, &kMmuOps, mm);
    if (as) g_host.aspaces.push_back(as);
    return as;
}

void engine_aspace_destroy(void* aspace)
{
    auto* as = static_cast<van_aspace*>(aspace);
    if (!as) return;
    if (g_host.selected == as) {
        van_cpu_set_aspace(g_host.cpu, nullptr);
        g_host.selected = nullptr;
    }
    std::erase(g_host.aspaces, as);
    van_aspace_destroy(as);
}

// The end of a run: the kernel's address spaces it did not destroy
void engine_end_run()
{
    if (g_host.cpu) van_cpu_set_aspace(g_host.cpu, nullptr);
    g_host.selected = nullptr;
    for (van_aspace* as : g_host.aspaces) van_aspace_destroy(as);
    g_host.aspaces.clear();
    g_host.translate = nullptr;
}

void engine_flush_tlb(void* aspace, uint64_t va, uint64_t len)
{
    if (aspace) van_aspace_flush_tlb(static_cast<van_aspace*>(aspace), va, len);
}

void engine_invalidate_code(void* host, uint64_t len) { van_engine_invalidate_code(g_host.engine, host, len); }

struct RunArgs {
    van_cpu_state* st;
    uint64_t budget;
    bool step;
    uint32_t kind;
    van_exit ex;
};

void run_on_engine_stack(void* p)
{
    auto* a = static_cast<RunArgs*>(p);
    a->kind = a->step ? van_run_step(g_host.cpu, a->st, &a->ex) : van_run(g_host.cpu, a->st, a->budget, &a->ex);
}

uint64_t engine_run(void* aspace, void* regs, uint64_t budget, uint64_t step, van_bridge_exit* out)
{
    leave_if_stopping();
    auto* as = static_cast<van_aspace*>(aspace);
    if (g_host.selected != as) {
        van_cpu_set_aspace(g_host.cpu, as);
        g_host.selected = as;
    }
    RunArgs a{static_cast<van_cpu_state*>(regs), budget, step != 0, 0, {}};
    g_host.run_pc.store(a.st->pc, std::memory_order_relaxed);
    g_host.in_guest.store(true, std::memory_order_release);
    // an interrupt raised before the run ends it at once
    if (g_host.pending.load(std::memory_order_acquire)) van_cpu_post(g_host.cpu, VAN_PENDING_IRQ);
    van_call_on_stack(&a, run_on_engine_stack, g_host.engine_stack);
    g_host.in_guest.store(false, std::memory_order_release);
    beat();
    // the pending word stays the record of what is pending
    van_cpu_clear(g_host.cpu, VAN_PENDING_IRQ);
    *out = van_bridge_exit{a.kind, a.ex.flags, a.ex.pc,     a.ex.fault_addr, a.ex.esr,
                           a.ex.access, a.ex.fault, a.ex.insn, a.ex.imm};
    return a.kind;
}

// ---- the device runtime (on the device models' stack) ----

template <typename F>
void on_device_stack(F&& fn)
{
    if (g_host.on_device_stack) {
        fn();
        return;
    }
    g_host.on_device_stack = true;
    van_call_on_stack(&fn, [](void* p) { (*static_cast<F*>(p))(); }, g_host.device_stack);
    g_host.on_device_stack = false;
}

int64_t dev_init(const char* options, uint64_t page_size, char* error, uint64_t error_size)
{
    if (van_um_host_abi_version() != VAN_UM_HOST_ABI_VERSION) {
        set_error(error, error_size, "the runtime's device ABI does not match");
        return -plat::kEPROTO;
    }
    if (!g_host.device_stack) g_host.device_stack = plat::make_stack(kDeviceStack);
    if (!g_host.device_stack) {
        set_error(error, error_size, "no stack for the device runtime");
        return -plat::kENOMEM;
    }
    const van_um_host_init_args args{VAN_UM_HOST_ABI_VERSION, sizeof(van_um_host_init_args), options,
                                     g_host.base, g_host.ram_end, static_cast<uint32_t>(page_size),
                                     VAN_UM_MODE_ENGINE};
    int ret = -1;
    on_device_stack([&] { ret = van_um_host_init(&args, error, error_size); });
    if (ret) return -plat::kEINVAL;
    current()->set_kick_handler(kick_from_devices, nullptr);
    return 0;
}

const void* dev_dtb(uint64_t* size)
{
    size_t len = 0;
    const void* blob = van_um_host_dtb(&len);
    *size = len;
    return blob;
}

int64_t dev_start(char* error, uint64_t error_size)
{
    int ret = -1;
    on_device_stack([&] { ret = van_um_host_start(error, error_size); });
    return ret ? -plat::kEINVAL : 0;
}

void dev_stop() { on_device_stack([] { van_um_host_stop(); }); }
uint64_t dev_region_count() { return van_um_host_mmio_region_count(); }

int64_t dev_region(uint64_t index, van_bridge_region* out)
{
    van_um_host_region r{};
    if (index > UINT32_MAX || van_um_host_mmio_region(static_cast<uint32_t>(index), &r)) return -plat::kEINVAL;
    *out = van_bridge_region{r.base, r.size, r.name};
    return 0;
}

int64_t dev_mmio_map(uint64_t phys, uint64_t size, uint64_t* handle)
{
    return van_um_host_mmio_map(phys, size, handle) ? -plat::kEINVAL : 0;
}

uint64_t dev_mmio_read(uint64_t handle, uint64_t offset, uint64_t size)
{
    uint64_t v = ~0ull;
    on_device_stack([&] { v = van_um_host_mmio_read(handle, offset, static_cast<uint32_t>(size)); });
    return v;
}

void dev_mmio_write(uint64_t handle, uint64_t offset, uint64_t size, uint64_t value)
{
    on_device_stack([&] { van_um_host_mmio_write(handle, offset, static_cast<uint32_t>(size), value); });
}

uint64_t dev_irq_count() { return van_um_host_irq_count(); }
void dev_irq_drain() { van_um_host_irq_drain(); }
int64_t dev_irq_next(uint64_t from) { return from > UINT32_MAX ? -1 : van_um_host_irq_next(static_cast<uint32_t>(from)); }
void dev_irq_mask(uint64_t line) { van_um_host_irq_mask(static_cast<uint32_t>(line)); }
void dev_irq_unmask(uint64_t line) { van_um_host_irq_unmask(static_cast<uint32_t>(line)); }
void dev_irq_ack(uint64_t line) { van_um_host_irq_ack(static_cast<uint32_t>(line)); }

int64_t dev_irq_retrigger(uint64_t line)
{
    return van_um_host_irq_retrigger(static_cast<uint32_t>(line)) ? -plat::kEINVAL : 0;
}

int64_t dev_irq_set_trigger(uint64_t line, uint64_t trigger)
{
    return van_um_host_irq_set_trigger(static_cast<uint32_t>(line), static_cast<uint32_t>(trigger))
               ? -plat::kEINVAL
               : 0;
}

int64_t dev_devmem_lookup(uint64_t phys, van_bridge_devmem* out)
{
    van_um_host_devmem m{};
    if (van_um_host_devmem_lookup(phys, &m)) return -plat::kEINVAL;
    *out = van_bridge_devmem{m.host, m.size, m.prot};
    return 0;
}

uint64_t dev_devmem_generation() { return van_um_host_devmem_generation(); }
uint64_t dev_devmem_enter() { return van_um_host_devmem_enter(); }
void dev_devmem_leave() { van_um_host_devmem_leave(); }

// ---- vCPUs ----

int64_t vcpu_start(uint64_t, void (*)(uint64_t), void*) { return -plat::kENOSYS; }

void vcpu_kick(uint64_t cpu)
{
    if (cpu == 0) wake_vcpu();
}

// On the vCPU: its thread's scheduling class follows what it runs
void vcpu_hint(uint64_t cpu, uint64_t hint)
{
    if (cpu != 0) return;
    g_host.hint.store(hint, std::memory_order_relaxed);
    if (!g_host.qos_map) return;
    const int qos = static_cast<int>(vcpu_qos_for_hint(hint));
    if (qos == g_host.qos) return;
    const uint64_t now = g_clock.now();
    if (g_host.qos >= 0)
        g_host.qos_ns[g_host.qos].fetch_add(now - g_host.qos_since.load(std::memory_order_relaxed),
                                            std::memory_order_relaxed);
    g_host.qos_since.store(now, std::memory_order_relaxed);
    g_host.qos = qos;
    g_host.qos_now.store(qos, std::memory_order_relaxed);
    plat::set_thread_qos(static_cast<VcpuQos>(qos));
    g_host.qos_changes.fetch_add(1, std::memory_order_relaxed);
}

// The vCPU's scheduling classes so far, for the log (any thread)
std::string qos_summary()
{
    if (!g_host.qos_map) return "vCPU QoS: fixed (vcpu_qos off)";
    uint64_t ns[5];
    for (int i = 0; i < 5; i++) ns[i] = g_host.qos_ns[i].load(std::memory_order_relaxed);
    const int now = g_host.qos_now.load(std::memory_order_relaxed);
    if (now >= 0) ns[now] += g_clock.now() - g_host.qos_since.load(std::memory_order_relaxed);
    char buf[256];
    std::snprintf(buf, sizeof(buf), "vCPU QoS: %llu changes; s in user-interactive %.1f, user-initiated %.1f, "
                  "default %.1f, utility %.1f, background %.1f",
                  static_cast<unsigned long long>(g_host.qos_changes.load()), ns[0] / 1e9, ns[1] / 1e9, ns[2] / 1e9,
                  ns[3] / 1e9, ns[4] / 1e9);
    return buf;
}

// ---- what the runtime gets beyond the C ABI ----

class HostServices final : public van::runtime::KernelServices {
public:
    bool map_file(int fd, uint64_t size, uint64_t* gpa, void** host, std::string* error) override
    {
        std::lock_guard<std::mutex> lock(g_host.files_lock);
        const uint64_t page = g_host.host_page;
        const uint64_t len = (size + page - 1) & ~(page - 1);
        if (!len || g_host.files_end - g_host.files_next < len) {
            if (error) *error = "no room in the files area (the option file's read-only disks changed?)";
            return false;
        }
        uint8_t* at = reinterpret_cast<uint8_t*>(addr_of(g_host.files_next));
        if (!plat::map_file(at, fd, len, error)) return false;
        *gpa = g_host.files_next;
        *host = at;
        g_host.files_next += len;
        return true;
    }

    void report(const char* when) override
    {
        const std::string q = qos_summary();
        char line[512];
        const int len = std::snprintf(line, sizeof(line),
                                      "van-kernel: %s: %s; suspended %llu times, the system slept %llu times, "
                                      "%llu ms in all\n",
                                      when, q.c_str(), static_cast<unsigned long long>(g_clock.suspensions()),
                                      static_cast<unsigned long long>(g_clock.sleeps()),
                                      static_cast<unsigned long long>(g_clock.suspended() / 1000000ull));
        if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    }

    void prefault_ram(uint64_t offset, uint64_t length) override
    {
        if (offset < g_host.mem_start || offset >= g_host.ram_end) {
            const uint64_t skip = offset < g_host.mem_start ? g_host.mem_start - offset : length;
            if (skip >= length) return;
            offset += skip;
            length -= skip;
        }
        length = std::min(length, g_host.ram_end - offset);
        plat::prefault(addr_of(offset), length);
    }
};

HostServices g_services;

// ---- faults of kernel code ----

void set_fault_hook(van_bridge_fault_fn hook) { g_host.fault_hook.store(hook, std::memory_order_release); }

// Whether this is the vCPU thread (async-signal-safe)
bool on_vcpu()
{
    return g_host.vcpu_known.load(std::memory_order_acquire) &&
           pthread_equal(pthread_self(), g_host.vcpu_self.load(std::memory_order_relaxed));
}

// Async-signal-safe text: a string, a number in hex
struct FaultLine {
    char buf[256];
    size_t len = 0;
    void put(const char* s)
    {
        while (*s && len < sizeof(buf)) buf[len++] = *s++;
    }
    void hex(uint64_t v)
    {
        char d[19] = "0x";
        int n = 0;
        char rev[16];
        do {
            rev[n++] = "0123456789abcdef"[v & 15];
            v >>= 4;
        } while (v && n < 16);
        for (int i = 0; i < n; i++) d[2 + i] = rev[n - 1 - i];
        d[2 + n] = 0;
        put(d);
    }
};

// A fault that kills the process: its signal, pc, fault address, the
// thread (the vCPU or another), the kernel's text, and the process's
// mappings (Linux), to kernel.log; once
void report_fatal_fault(int sig, const siginfo_t* si, uint64_t pc)
{
    static std::atomic<bool> reported{false};
    if (reported.exchange(true)) return;
    FaultLine l;
    l.put(sig == SIGBUS ? "van-kernel: fatal SIGBUS" : "van-kernel: fatal SIGSEGV");
    l.put(" at pc ");
    l.hex(pc);
    l.put(", address ");
    l.hex(reinterpret_cast<uint64_t>(si->si_addr));
    l.put(", code ");
    l.hex(static_cast<uint64_t>(si->si_code));
    l.put(on_vcpu() ? ", on the vCPU" : ", on a host thread");
    l.put(g_host.in_guest.load(std::memory_order_relaxed) ? " (in an engine run)" : "");
    l.put("; kernel text ");
    l.hex(reinterpret_cast<uint64_t>(g_host.base));
    l.put("+");
    l.hex(g_host.text_end);
    l.put("; mappings follow\n");
    write_all(2, l.buf, l.len);
    plat::write_maps(2);
}

void on_fault(int sig, siginfo_t* si, void* ctx)
{
    const uint64_t pc = plat::fault_pc(ctx);
    const uint64_t text = reinterpret_cast<uint64_t>(g_host.base);
    const van_bridge_fault_fn hook = g_host.fault_hook.load(std::memory_order_acquire);
    if (hook && on_vcpu() && pc >= text && pc - text < g_host.text_end) {
        van_bridge_fault f{};
        plat::fault_read(ctx, si, f);
        if (hook(&f) == 0) {
            plat::fault_write(ctx, f);
            return;
        }
    }
    // not a fault the kernel handles: reported, then the default action
    // (the fault again, at once, on return)
    report_fatal_fault(sig, si, pc);
    signal(sig, SIG_DFL);
}

bool install_fault_handler(std::string* why)
{
    stack_t ss{};
    ss.ss_size = kSignalStack;
    ss.ss_sp = plat::make_stack(kSignalStack);
    if (!ss.ss_sp) return why && (*why = "no signal stack", false);
    ss.ss_sp = static_cast<char*>(ss.ss_sp) - kSignalStack;
    if (sigaltstack(&ss, nullptr) != 0) return why && (*why = "sigaltstack failed", false);
    struct sigaction sa{};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, nullptr) != 0 || sigaction(SIGBUS, &sa, nullptr) != 0)
        return why && (*why = "sigaction failed", false);
    return true;
}

// ---- the stall watchdog ----
//
// Interrupts are polled (the kernel takes the pending word when it enables
// them, in cpu_relax() and after an engine run or an idle wait): kernel
// code that loops without doing either, an engine run that misses its
// pending bit or a lost wake-up stops the guest for good. The watchdog
// thread looks at the pending word and the vCPU's beats every quarter of
// its threshold (at most every second); when an interrupt has stayed
// pending, or the vCPU has not beaten, for the threshold, it logs the stall
// and samples of the vCPU's registers and frame chain (a signal to the vCPU
// thread, whose handler copies them; the chain is read without faulting),
// again every minute while it lasts. Kernel locations are offsets in the
// image ("kernel+0x..."), host ones offsets in their module.

constexpr uint64_t kDefaultStallMs = 10000;
// ignored by default; only the vCPU thread leaves it unblocked
constexpr int kSampleSignal = SIGURG;
constexpr int kSampleFrames = 12;
constexpr int kSamplesPerReport = 5;
constexpr uint64_t kSampleGapNs = 200000000ull;
constexpr uint64_t kSampleWaitNs = 500000000ull;
constexpr uint64_t kStallRepeatNs = 60000000000ull;
constexpr int kStallReportsMax = 10;

struct Watchdog {
    std::mutex lock;
    std::condition_variable cv;
    bool stop = false;
    std::thread thread;
    // the last sample: the vCPU's handler stores the registers, then
    // moves seq
    std::atomic<uint64_t> seq{0};
    std::atomic<uint64_t> pc{0}, lr{0}, fp{0}, sp{0};
    std::atomic<bool> in_guest{false};
};

Watchdog g_watch;

void on_sample(int, siginfo_t* si, void* ctx)
{
    if (!on_vcpu()) return;
    van_bridge_fault f{};
    plat::fault_read(ctx, si, f);
    g_watch.pc.store(f.pc, std::memory_order_relaxed);
    g_watch.lr.store(f.x[30], std::memory_order_relaxed);
    g_watch.fp.store(f.x[29], std::memory_order_relaxed);
    g_watch.sp.store(f.sp, std::memory_order_relaxed);
    g_watch.in_guest.store(g_host.in_guest.load(std::memory_order_relaxed), std::memory_order_relaxed);
    g_watch.seq.fetch_add(1, std::memory_order_release);
}

struct Sample {
    uint64_t pc, lr, fp, sp;
    bool in_guest;
};

// Signals the vCPU and waits (bounded) for its handler's registers
bool sample_vcpu(Sample& out)
{
    if (!g_host.vcpu_known.load(std::memory_order_acquire)) return false;
    const uint64_t seq = g_watch.seq.load(std::memory_order_acquire);
    if (pthread_kill(g_host.vcpu_self.load(std::memory_order_relaxed), kSampleSignal) != 0) return false;
    const uint64_t deadline = plat::monotonic_ns() + kSampleWaitNs;
    while (g_watch.seq.load(std::memory_order_acquire) == seq) {
        if (plat::monotonic_ns() >= deadline) return false;
        usleep(1000);
    }
    out = Sample{g_watch.pc.load(std::memory_order_relaxed), g_watch.lr.load(std::memory_order_relaxed),
                 g_watch.fp.load(std::memory_order_relaxed), g_watch.sp.load(std::memory_order_relaxed),
                 g_watch.in_guest.load(std::memory_order_relaxed)};
    return true;
}

// A code address without the pointer-authentication bits a saved return
// address may carry (every host and kernel address is below 2^48)
uint64_t code_address(uint64_t a) { return a & ((1ull << 48) - 1); }

bool in_text(uint64_t a)
{
    const uint64_t text = reinterpret_cast<uint64_t>(g_host.base);
    return a >= text && a - text < g_host.text_end;
}

std::string where(uint64_t a)
{
    char buf[256];
    a = code_address(a);
    Dl_info info{};
    if (in_text(a)) {
        std::snprintf(buf, sizeof(buf), "kernel+0x%llx",
                      static_cast<unsigned long long>(a - reinterpret_cast<uint64_t>(g_host.base)));
    } else if (a && dladdr(reinterpret_cast<void*>(a), &info) && info.dli_fname && info.dli_fbase) {
        const char* slash = std::strrchr(info.dli_fname, '/');
        std::snprintf(buf, sizeof(buf), "%s+0x%llx", slash ? slash + 1 : info.dli_fname,
                      static_cast<unsigned long long>(a - reinterpret_cast<uint64_t>(info.dli_fbase)));
    } else {
        std::snprintf(buf, sizeof(buf), "0x%llx", static_cast<unsigned long long>(a));
    }
    return buf;
}

// The return addresses of the frame chain from fp; *kernel gets the first
// in the kernel's text when it has none yet
std::string frame_chain(uint64_t fp, uint64_t* kernel)
{
    std::string out;
    for (int i = 0; i < kSampleFrames && fp && (fp & 7) == 0; i++) {
        uint64_t record[2];
        if (!plat::read_memory(fp, record, sizeof(record))) break;
        const uint64_t ret = code_address(record[1]);
        if (!ret) break;
        out += ' ';
        out += where(ret);
        if (*kernel == ~0ull && in_text(ret)) *kernel = ret;
        if (record[0] == fp) break;
        fp = record[0];
    }
    return out;
}

void report_stall(const char* what, uint64_t ms, bool first)
{
    char line[512];
    int len = std::snprintf(line, sizeof(line), "van-kernel: stall: %s for %llu ms\n", what,
                            static_cast<unsigned long long>(ms));
    if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    for (int i = 0; i < kSamplesPerReport; i++) {
        if (i) usleep(static_cast<useconds_t>(kSampleGapNs / 1000));
        Sample sm{};
        std::string text;
        if (!sample_vcpu(sm)) {
            text = "the vCPU did not answer";
        } else {
            // the innermost kernel frame: the pc, a host leaf's return
            // address, or the chain's first
            const uint64_t pc = code_address(sm.pc), lr = code_address(sm.lr);
            uint64_t kernel = in_text(pc) ? pc : in_text(lr) ? lr : ~0ull;
            const std::string chain = frame_chain(sm.fp, &kernel);
            char head[256];
            if (sm.in_guest)
                std::snprintf(head, sizeof(head), "in an engine run from guest pc 0x%llx",
                              static_cast<unsigned long long>(g_host.run_pc.load(std::memory_order_relaxed)));
            else
                std::snprintf(head, sizeof(head), "in the kernel");
            text = std::string(head) + ", pc " + where(pc) + ", lr " + where(lr) + ", frames" +
                   (chain.empty() ? std::string(" none") : chain);
            if (first && i == 0)
                g_host.stall_pc.store(kernel == ~0ull ? ~0ull : kernel - reinterpret_cast<uint64_t>(g_host.base),
                                      std::memory_order_relaxed);
        }
        len = std::snprintf(line, sizeof(line), "van-kernel: stall: sample %d: %s\n", i + 1, text.c_str());
        if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    }
}

void watchdog_loop()
{
    const uint64_t threshold = g_host.stall_ns;
    const auto interval = std::chrono::nanoseconds(
        std::min<uint64_t>(1000000000ull, std::max<uint64_t>(threshold / 4, 10000000ull)));
    uint64_t last_raises = g_host.raises.load(std::memory_order_relaxed);
    uint64_t last_beats = g_host.beats.load(std::memory_order_relaxed);
    // on the guest's clock: a suspension of the process is no stall
    uint64_t pending_since = 0, quiet_since = g_clock.now(), reported_at = 0;
    bool stalled = false;
    int reports = 0;
    std::unique_lock<std::mutex> lock(g_watch.lock);
    while (!g_watch.stop) {
        g_watch.cv.wait_for(lock, interval);
        if (g_watch.stop) break;
        const uint64_t now = g_clock.now();
        if (!g_host.entered.load(std::memory_order_acquire)) {
            quiet_since = now;
            continue;
        }
        const uint64_t pending = g_host.pending.load(std::memory_order_acquire);
        const uint64_t raises = g_host.raises.load(std::memory_order_relaxed);
        const uint64_t beats = g_host.beats.load(std::memory_order_relaxed);
        // nonzero since the last look without becoming zero (no new
        // raise from zero): the same interrupts are still pending
        if (!pending) pending_since = 0;
        else if (raises != last_raises || !pending_since) pending_since = now;
        last_raises = raises;
        if (beats != last_beats) quiet_since = now;
        last_beats = beats;

        const bool not_taken = pending_since && now - pending_since >= threshold;
        const bool quiet = now - quiet_since >= threshold;
        if (!not_taken && !quiet) {
            stalled = false;
            continue;
        }
        const bool first = !stalled;
        if ((first || now - reported_at >= kStallRepeatNs) && reports < kStallReportsMax) {
            if (first) g_host.stalls.fetch_add(1, std::memory_order_relaxed);
            char what[160];
            if (not_taken)
                std::snprintf(what, sizeof(what), "interrupts 0x%llx pending, not taken",
                              static_cast<unsigned long long>(pending));
            else
                std::snprintf(what, sizeof(what), "no clock, timer, idle wait or engine-run end on the vCPU");
            const uint64_t ms = (now - (not_taken ? pending_since : quiet_since)) / 1000000ull;
            lock.unlock();
            report_stall(what, ms, first);
            lock.lock();
            reported_at = now;
            reports++;
        }
        stalled = true;
    }
}

bool watchdog_start(std::string* why)
{
    if (!g_host.stall_ns) return true;
    struct sigaction sa{};
    sa.sa_sigaction = on_sample;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    if (sigaction(kSampleSignal, &sa, nullptr) != 0) return why && (*why = "sigaction failed", false);
    {
        std::lock_guard<std::mutex> lock(g_watch.lock);
        g_watch.stop = false;  // a run before this one stopped it
    }
    g_watch.thread = van::runtime::start_host_thread(watchdog_loop);
    return true;
}

void watchdog_stop()
{
    {
        std::lock_guard<std::mutex> lock(g_watch.lock);
        g_watch.stop = true;
    }
    g_watch.cv.notify_all();
    if (g_watch.thread.joinable()) g_watch.thread.join();
}

// ---- loading ----

uint64_t parse_size(const std::string& s)
{
    char* end = nullptr;
    unsigned long long v = std::strtoull(s.c_str(), &end, 0);
    switch (end && *end ? *end : 0) {
    case 'G': case 'g': v <<= 10; [[fallthrough]];
    case 'M': case 'm': v <<= 10; [[fallthrough]];
    case 'K': case 'k': v <<= 10; break;
    default: break;
    }
    return v;
}

// The value of the last word "<key>..." of the command line
std::string cmdline_value(const std::string& cmdline, const std::string& key)
{
    std::string value;
    size_t p = 0;
    while (p < cmdline.size()) {
        while (p < cmdline.size() && cmdline[p] == ' ') p++;
        size_t e = cmdline.find(' ', p);
        if (e == std::string::npos) e = cmdline.size();
        if (cmdline.compare(p, key.size(), key) == 0) value = cmdline.substr(p + key.size(), e - p - key.size());
        p = e;
    }
    return value;
}

// The files area for the option file's read-only disks: each file's size
// in whole host pages (none when the runtime puts no disk in a host
// window, or the file cannot be read: the runtime then reports it)
uint64_t files_size(const van::runtime::Config& cfg, uint64_t page)
{
    if (!cfg.host_windows) return 0;
    uint64_t total = 0;
    for (const auto& d : cfg.disks) {
        struct stat st{};
        if (d.path.empty() || !d.read_only || stat(d.path.c_str(), &st) != 0 || st.st_size <= 0) continue;
        total += (static_cast<uint64_t>(st.st_size) + page - 1) & ~(page - 1);
    }
    return total;
}

bool read_file(const std::string& path, std::vector<uint8_t>& out, std::string* why)
{
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return why && (*why = path + ": " + std::strerror(errno), false);
    out.clear();
    uint8_t buf[1 << 16];
    for (;;) {
        const size_t n = std::fread(buf, 1, sizeof(buf), f);
        out.insert(out.end(), buf, buf + n);
        if (n < sizeof(buf)) break;
    }
    const bool ok = !std::ferror(f);
    std::fclose(f);
    return ok || (why && (*why = path + ": read error", false));
}

// The window of a run whose kernel is gone (at the end of the run): the
// files area and the virtual area (the kernel's other views of RAM)
// reserved again, and RAM's memory object freed with its linear mapping, so
// none of its pages stays in the process's footprint; a later run creates
// RAM anew
void release_window()
{
    plat::unmap(addr_of(g_host.ram_end), g_host.window_size - g_host.ram_end);
    plat::release_ram(g_host.base + g_host.mem_start, g_host.ram_end - g_host.mem_start);
    g_host.ram_live = false;
}

bool load(const van_kernel_host_options& o, std::string* why)
{
    const uint64_t system_page = plat::system_page();
    uint64_t page = o.host_page_size ? o.host_page_size : system_page;
    if (page < system_page || (page & (page - 1)))
        return why && (*why = "the host page size must be a power of two of at least the system's", false);
    const uint64_t previous_page = g_host.host_page;
    g_host.cmdline = o.cmdline ? o.cmdline : "";
    g_host.log = o.log;
    g_host.log_opaque = o.log_opaque;

    if (!o.image || !plat::open_image(o.image, g_host.image, why)) return false;
    Image image;
    std::string reason;
    if (!parse_image(g_host.image.data, g_host.image.size, page, image, &reason))
        return why && (*why = std::string(o.image) + ": " + reason, false);
    if (image.bridge_abi != VAN_BRIDGE_ABI_VERSION)
        return why && (*why = std::string(o.image) + ": bridge ABI " + std::to_string(image.bridge_abi) +
                              ", this host's is " + std::to_string(VAN_BRIDGE_ABI_VERSION),
                       false);

    // RAM: mem= (UML's default 64 MiB), the image included, in host pages
    const std::string mem = cmdline_value(g_host.cmdline, "mem=");
    uint64_t ram = mem.empty() ? (64ull << 20) : parse_size(mem);
    ram = (ram + page - 1) & ~(page - 1);
    if (ram <= image.image_end) return why && (*why = "mem= leaves no RAM after the image", false);
    const std::string initrd = cmdline_value(g_host.cmdline, "initrd=");
    if (!initrd.empty() && !read_file(initrd, g_host.initrd, why)) return false;

    const uint64_t vmalloc = o.vmalloc_size ? (o.vmalloc_size + page - 1) & ~(page - 1) : kDefaultVmalloc;
    g_host.stall_ns = o.stall_ms == UINT64_MAX ? 0
                      : o.stall_ms         ? std::min<uint64_t>(o.stall_ms, 1ull << 40) * 1000000ull
                                           : kDefaultStallMs * 1000000ull;
    // the option file's settings of the host (the runtime reads it again,
    // and reports what is wrong with it)
    van::runtime::Config cfg;
    const std::string options = cmdline_value(g_host.cmdline, "vanrt=");
    if (options.empty() || !van::runtime::load_config(options, cfg, nullptr)) cfg = van::runtime::Config{};
    g_host.qos_map = cfg.vcpu_qos;
    const uint64_t files = options.empty() ? 0 : files_size(cfg, page);

    // An earlier run's window: the same one for the same layout, else a
    // new one (the old stays reserved); its RAM went at the end of that run
    // (here only after a load that failed)
    const bool reuse = g_host.base && previous_page == page && g_host.text_end == image.text_end &&
                       g_host.mem_start == image.mem_start && g_host.ram_end == ram && g_host.layout_files == files &&
                       g_host.layout_vmalloc == vmalloc;
    if (g_host.base && g_host.ram_live) release_window();
    g_host.host_page = page;
    g_host.text_end = image.text_end;
    g_host.entry = image.entry;
    g_host.mem_start = image.mem_start;
    g_host.ram_end = ram;
    g_host.layout_files = files;
    g_host.layout_vmalloc = vmalloc;
    g_host.files_end = ram + files;
    g_host.files_next = ram;
    g_host.window_size = ram + files + vmalloc;
    if (!reuse) {
        g_host.base = plat::reserve_window(g_host.window_size, page, kUserTop, kWindowTop, why);
        if (!g_host.base) return false;
    }
    van::runtime::set_kernel_services(&g_services);

    // the text, read-only and executable, in place; RAM from the first
    // writable page, one memory object, new for each run
    if (!plat::map_text(g_host.image, g_host.base, image.text_end, why)) return false;
    if (!plat::create_ram(g_host.base + image.mem_start, ram - image.mem_start, why)) return false;
    g_host.ram_live = true;
    place_writable(image, g_host.image.data, g_host.base);
    // the read-only part and the writable bytes are in the window now
    g_host.image.owned.clear();
    g_host.image.owned.shrink_to_fit();

    van_bridge& b = g_host.bridge;
    b.magic = VAN_BRIDGE_MAGIC;
    b.abi_version = VAN_BRIDGE_ABI_VERSION;
    b.size = sizeof(b);
    b.host_page_size = page;
    b.window_base = reinterpret_cast<uint64_t>(g_host.base);
    b.window_size = g_host.window_size;
    b.mem_start = image.mem_start;
    b.ram_end = ram;
    b.files_end = g_host.files_end;
    b.cmdline = g_host.cmdline.c_str();
    b.initrd = g_host.initrd.empty() ? nullptr : g_host.initrd.data();
    b.initrd_size = g_host.initrd.size();
    b.pending = reinterpret_cast<uint64_t*>(&g_host.pending);
    b.mem_map = mem_map;
    b.mem_unmap = mem_unmap;
    b.mem_protect = mem_protect;
    b.mem_discard = mem_discard;
    b.time_monotonic = time_monotonic;
    b.time_realtime = time_realtime;
    b.timer_set = timer_set;
    b.idle_wait = idle_wait;
    b.time_suspended = time_suspended;
    b.log = log_text;
    b.random = random_bytes;
    b.engine_init = engine_init;
    b.engine_aspace_create = engine_aspace_create;
    b.engine_aspace_destroy = engine_aspace_destroy;
    b.engine_flush_tlb = engine_flush_tlb;
    b.engine_invalidate_code = engine_invalidate_code;
    b.engine_run = engine_run;
    b.dev_init = dev_init;
    b.dev_dtb = dev_dtb;
    b.dev_start = dev_start;
    b.dev_stop = dev_stop;
    b.dev_region_count = dev_region_count;
    b.dev_region = dev_region;
    b.dev_mmio_map = dev_mmio_map;
    b.dev_mmio_read = dev_mmio_read;
    b.dev_mmio_write = dev_mmio_write;
    b.dev_irq_count = dev_irq_count;
    b.dev_irq_drain = dev_irq_drain;
    b.dev_irq_next = dev_irq_next;
    b.dev_irq_mask = dev_irq_mask;
    b.dev_irq_unmask = dev_irq_unmask;
    b.dev_irq_ack = dev_irq_ack;
    b.dev_irq_retrigger = dev_irq_retrigger;
    b.dev_irq_set_trigger = dev_irq_set_trigger;
    b.dev_devmem_lookup = dev_devmem_lookup;
    b.dev_devmem_generation = dev_devmem_generation;
    b.dev_devmem_enter = dev_devmem_enter;
    b.dev_devmem_leave = dev_devmem_leave;
    b.ncpus = 1;
    b.vcpu_start = vcpu_start;
    b.vcpu_kick = vcpu_kick;
    b.vcpu_hint = vcpu_hint;
    b.set_fault_hook = set_fault_hook;
    b.fatal = fatal;
    return true;
}

struct VcpuArgs {
    van_kernel_entry_fn entry;
    int64_t result;
    std::string error;
};

void* vcpu_main(void* p)
{
    auto* a = static_cast<VcpuArgs*>(p);
    // who the vCPU is, before any fault can reach the handler
    g_host.vcpu_self.store(pthread_self(), std::memory_order_relaxed);
    g_host.vcpu_known.store(true, std::memory_order_release);
    // only the synchronous fault signals reach the vCPU
    sigset_t set;
    sigfillset(&set);
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP}) sigdelset(&set, s);
    // and the watchdog's samples
    if (g_host.stall_ns) sigdelset(&set, kSampleSignal);
    pthread_sigmask(SIG_SETMASK, &set, nullptr);
    if (!install_fault_handler(&a->error) || !watchdog_start(&a->error)) {
        a->result = -1;
        return nullptr;
    }
    g_host.entered.store(true, std::memory_order_release);
    if (sigsetjmp(g_host.leave, 0) == 0) {
        g_host.can_leave = true;
        a->result = a->entry(&g_host.bridge);
    } else {
        // left the kernel on a stop request (leave_if_stopping())
        a->result = VAN_KERNEL_HOST_STOPPED;
    }
    g_host.can_leave = false;
    g_host.entered.store(false, std::memory_order_release);
    // The device runtime, which the kernel stops when it halts or reboots:
    // stopped and gone, so a later run makes its own
    van::runtime::destroy_current();
    // while this thread lives: the watchdog signals it
    watchdog_stop();
    return nullptr;
}

// What a run starts from (the fields an earlier run of the process left)
void reset_run()
{
    g_host.stop_requested.store(false, std::memory_order_release);
    g_host.pending.store(0, std::memory_order_release);
    g_host.raises.store(0);
    g_host.beats.store(0);
    g_host.run_pc.store(0);
    g_host.entered.store(false);
    g_host.in_guest.store(false);
    g_host.vcpu_known.store(false, std::memory_order_release);
    g_host.fault_hook.store(nullptr, std::memory_order_release);
    g_host.maps.store(0);
    g_host.unmaps.store(0);
    g_host.protects.store(0);
    g_host.discards.store(0);
    g_host.refused.store(0);
    g_host.stalls.store(0);
    g_host.stall_pc.store(~0ull);
    g_host.hint.store(~0ull);
    g_host.qos_changes.store(0);
    g_host.qos = -1;
    g_host.qos_now.store(-1);
    for (auto& ns : g_host.qos_ns) ns.store(0);
    g_host.qos_since.store(0);
    g_host.on_device_stack = false;
    std::lock_guard<std::mutex> lock(g_host.timer_lock);
    g_host.timer_deadline = 0;
    g_host.timer_period = 0;
}

}  // namespace
}  // namespace van::runtime::kernel

using namespace van::runtime::kernel;

extern "C" int64_t van_kernel_host_run(const struct van_kernel_host_options* options, char* error,
                                        size_t error_size)
{
    std::string why;
    if (!options || options->size < sizeof(*options)) {
        set_error(error, error_size, "bad options");
        return -1;
    }
    if (g_host.running.exchange(true)) {
        set_error(error, error_size, "a kernel runs in this process");
        return -1;
    }
    reset_run();
    if (!load(*options, &why) || !platform::timer_start(timer_expired, &why)) {
        set_error(error, error_size, why.c_str());
        g_host.running.store(false);
        return -1;
    }
    heartbeat_start();

    // the entry point, at its link address in the window
    VcpuArgs a{reinterpret_cast<van_kernel_entry_fn>(reinterpret_cast<uint64_t>(g_host.base) + g_host.entry), 0,
               {}};
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kVcpuStack);
    int64_t result = -1;
    if (pthread_create(&g_host.vcpu_thread, &attr, vcpu_main, &a) == 0) {
        pthread_join(g_host.vcpu_thread, nullptr);
        result = a.result;
        if (result < 0 && !a.error.empty()) set_error(error, error_size, a.error.c_str());
        else if (result < 0) set_error(error, error_size, "the kernel refused the bridge table");
    } else {
        set_error(error, error_size, "cannot start the vCPU thread");
    }
    pthread_attr_destroy(&attr);
    platform::timer_stop();
    heartbeat_stop();
    // the kernel's address spaces it left (the engine and its vCPU stay)
    engine_end_run();
    // the kernel and the devices are gone: its RAM given back now, not at
    // a later run's load (a stopped guest would keep it)
    if (g_host.base && g_host.ram_live) {
        const uint64_t t0 = plat::monotonic_ns();
        release_window();
        char ram[128];
        const int n = std::snprintf(ram, sizeof(ram), "van-kernel: the window's RAM given back in %llu ms\n",
                                    static_cast<unsigned long long>((plat::monotonic_ns() - t0) / 1000000ull));
        if (n > 0) log_text(ram, std::min<uint64_t>(static_cast<uint64_t>(n), sizeof(ram) - 1));
    }

    char line[256];
    const int len = std::snprintf(
        line, sizeof(line), "van-kernel: window calls: %llu map, %llu unmap, %llu protect, %llu discard; %llu refused\n",
        static_cast<unsigned long long>(g_host.maps.load()), static_cast<unsigned long long>(g_host.unmaps.load()),
        static_cast<unsigned long long>(g_host.protects.load()),
        static_cast<unsigned long long>(g_host.discards.load()),
        static_cast<unsigned long long>(g_host.refused.load()));
    if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    if (g_clock.suspensions() || g_clock.sleeps()) {
        const int n = std::snprintf(line, sizeof(line),
                                    "van-kernel: the host was suspended %llu times and its system slept %llu times, "
                                    "%llu ms in all\n",
                                    static_cast<unsigned long long>(g_clock.suspensions()),
                                    static_cast<unsigned long long>(g_clock.sleeps()),
                                    static_cast<unsigned long long>(g_clock.suspended() / 1000000ull));
        if (n > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(n), sizeof(line) - 1));
    }
    if (result == VAN_KERNEL_HOST_STOPPED) {
        static const char stopped[] = "van-kernel: the kernel left on a stop request\n";
        log_text(stopped, sizeof(stopped) - 1);
    }
    g_host.running.store(false, std::memory_order_release);
    return result;
}

extern "C" int van_kernel_host_request_stop(void)
{
    if (!g_host.running.load(std::memory_order_acquire)) return -1;
    g_host.stop_requested.store(true, std::memory_order_release);
    // out of an idle wait or an engine run, to where it leaves
    wake_vcpu();
    return 0;
}

extern "C" int van_kernel_host_get_stats(struct van_kernel_host_stats* out)
{
    if (!out || out->size < sizeof(*out)) return -1;
    out->maps = g_host.maps.load();
    out->unmaps = g_host.unmaps.load();
    out->protects = g_host.protects.load();
    out->discards = g_host.discards.load();
    out->refused = g_host.refused.load();
    out->stalls = g_host.stalls.load();
    out->stall_pc = g_host.stall_pc.load();
    out->suspensions = g_clock.suspensions();
    out->suspended_ns = g_clock.suspended();
    out->sleeps = g_clock.sleeps();
    out->slept_ns = g_clock.slept();
    out->vcpu_hint = g_host.hint.load();
    out->qos_changes = g_host.qos_changes.load();
    return 0;
}
