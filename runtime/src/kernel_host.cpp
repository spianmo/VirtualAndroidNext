// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host of the freestanding kernel on Linux (van/kernel_host.h): the
// window, RAM and the image's mappings, and the bridge table's slots
// (van/kernel_bridge.h). The kernel runs on a vCPU thread of its own; the
// timer and the device runtime's threads raise interrupts as bits in the
// pending word and wake the vCPU (a futex for its idle wait, the engine's
// pending bit for a run).
//
// The Linux host stands in for Darwin: the text is mapped from the image
// file read-only (Darwin aliases a signed section), RAM is one shared
// memory file (Darwin: one memory entry) and with a host page size of
// 16 KiB every map, unmap, protect and discard is refused unless it is in
// whole 16 KiB pages, as an Apple host would.
#include "van/kernel_host.h"

#include <fcntl.h>
#include <linux/futex.h>
#include <pthread.h>
#include <signal.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "kernel_image.h"
#include "van/engine.h"
#include "van/kernel_bridge.h"
#include "van/runtime/runtime.h"
#include "van/um_host.h"

extern "C" void van_call_on_stack(void* arg, void (*fn)(void*), void* top);

namespace van::runtime::kernel {
namespace {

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

constexpr uint64_t kDefaultVmalloc = 4ull << 30;
// The kernel's user address space is [0, 2^39): its own addresses must lie
// above it, so the window is reserved from 1 TiB up.
constexpr uint64_t kWindowHint = 1ull << 40;
constexpr uint64_t kUserTop = 1ull << 39;
constexpr size_t kVcpuStack = 8u << 20;
constexpr size_t kEngineStack = 512u << 10;
constexpr size_t kDeviceStack = 1u << 20;
constexpr size_t kSignalStack = 256u << 10;
constexpr size_t kGuard = 64u << 10;

uint64_t now_ns(clockid_t clock)
{
    timespec ts{};
    clock_gettime(clock, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

// A stack of size bytes with a guard below it; returns its top
char* make_stack(size_t size)
{
    void* p = mmap(nullptr, size + kGuard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                   -1, 0);
    if (p == MAP_FAILED) return nullptr;
    if (mprotect(p, kGuard, PROT_NONE) != 0) return nullptr;
    return static_cast<char*>(p) + kGuard + size;
}

// The process's one kernel host
struct Host {
    // the window
    uint8_t* base = nullptr;
    uint64_t window_size = 0;
    uint64_t host_page = 0;
    uint64_t text_end = 0;
    uint64_t mem_start = 0;
    uint64_t ram_end = 0;
    uint64_t entry = 0;  // link address of van_kernel_entry
    int ram_fd = -1;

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

    // the timer
    std::mutex timer_lock;
    std::condition_variable timer_cv;
    uint64_t timer_deadline = 0;
    uint64_t timer_period = 0;
    bool timer_stop = false;
    std::thread timer_thread;

    std::atomic<van_bridge_fault_fn> fault_hook{nullptr};
    pthread_t vcpu_thread{};

    // the window calls (mem_*) the kernel made, and how many were refused
    std::atomic<uint64_t> maps{0}, unmaps{0}, protects{0}, discards{0}, refused{0};
};

Host g_host;

// ---- interrupts ----

void wake_vcpu()
{
    if (g_host.cpu) van_cpu_post(g_host.cpu, VAN_PENDING_IRQ);
    // the low word holds every bit: the idle wait watches it
    syscall(SYS_futex, reinterpret_cast<uint32_t*>(&g_host.pending), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr,
            0);
}

void raise(uint64_t bits)
{
    g_host.pending.fetch_or(bits, std::memory_order_acq_rel);
    wake_vcpu();
}

void timer_loop()
{
    std::unique_lock<std::mutex> lock(g_host.timer_lock);
    while (!g_host.timer_stop) {
        if (!g_host.timer_deadline) {
            g_host.timer_cv.wait(lock);
            continue;
        }
        const uint64_t now = now_ns(CLOCK_MONOTONIC);
        if (now < g_host.timer_deadline) {
            // std::chrono::steady_clock is CLOCK_MONOTONIC
            g_host.timer_cv.wait_for(lock, std::chrono::nanoseconds(g_host.timer_deadline - now));
            continue;
        }
        uint64_t bits = VAN_BRIDGE_PENDING_TIMER;
        if (g_host.in_guest.load(std::memory_order_acquire)) bits |= VAN_BRIDGE_PENDING_TIMER_USER;
        if (g_host.timer_period) {
            g_host.timer_deadline += g_host.timer_period;
            if (g_host.timer_deadline <= now) g_host.timer_deadline = now + g_host.timer_period;
        } else {
            g_host.timer_deadline = 0;
        }
        raise(bits);
    }
}

void kick_from_devices(void*) { raise(VAN_BRIDGE_PENDING_DEVICE); }

// ---- window and memory ----

bool aligned(uint64_t v) { return (v & (g_host.host_page - 1)) == 0; }

uint64_t addr_of(uint64_t phys) { return reinterpret_cast<uint64_t>(g_host.base) + phys; }

int prot_of(uint64_t prot)
{
    return ((prot & VAN_BRIDGE_PROT_READ) ? PROT_READ : 0) | ((prot & VAN_BRIDGE_PROT_WRITE) ? PROT_WRITE : 0);
}

// [addr, addr + len) inside [lo, hi) of the window, in whole host pages
bool in_window(uint64_t addr, uint64_t len, uint64_t lo, uint64_t hi)
{
    return aligned(addr) && aligned(len) && len && addr >= addr_of(lo) && addr <= addr_of(hi) &&
           addr_of(hi) - addr >= len;
}

void log_text(const char* text, uint64_t len);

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
    return -EINVAL;
}

int64_t mem_map(uint64_t addr, uint64_t phys, uint64_t len, uint64_t prot)
{
    g_host.maps.fetch_add(1, std::memory_order_relaxed);
    if ((prot & ~(VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE)) || !aligned(phys) ||
        !in_window(addr, len, g_host.ram_end, g_host.window_size) || phys < g_host.mem_start ||
        phys > g_host.ram_end || g_host.ram_end - phys < len)
        return refuse("mem_map", addr, phys, len, prot);
    void* p = mmap(reinterpret_cast<void*>(addr), len, prot_of(prot), MAP_SHARED | MAP_FIXED, g_host.ram_fd,
                   static_cast<off_t>(phys - g_host.mem_start));
    return p == MAP_FAILED ? -errno : 0;
}

int64_t mem_unmap(uint64_t addr, uint64_t len)
{
    g_host.unmaps.fetch_add(1, std::memory_order_relaxed);
    if (!in_window(addr, len, g_host.ram_end, g_host.window_size)) return refuse("mem_unmap", addr, len);
    void* p = mmap(reinterpret_cast<void*>(addr), len, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? -errno : 0;
}

int64_t mem_protect(uint64_t addr, uint64_t len, uint64_t prot)
{
    g_host.protects.fetch_add(1, std::memory_order_relaxed);
    if ((prot & ~(VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE)) ||
        !in_window(addr, len, g_host.mem_start, g_host.window_size))
        return refuse("mem_protect", addr, len, prot);
    return mprotect(reinterpret_cast<void*>(addr), len, prot_of(prot)) == 0 ? 0 : -errno;
}

int64_t mem_discard(uint64_t phys, uint64_t len)
{
    g_host.discards.fetch_add(1, std::memory_order_relaxed);
    if (!aligned(phys) || !aligned(len) || !len || phys < g_host.mem_start || phys > g_host.ram_end ||
        g_host.ram_end - phys < len)
        return refuse("mem_discard", phys, len);
    return fallocate(g_host.ram_fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                     static_cast<off_t>(phys - g_host.mem_start), static_cast<off_t>(len)) == 0
               ? 0
               : -errno;
}

// ---- time ----

uint64_t time_monotonic() { return now_ns(CLOCK_MONOTONIC); }
uint64_t time_realtime() { return now_ns(CLOCK_REALTIME); }

void timer_set(uint64_t deadline, uint64_t period)
{
    {
        std::lock_guard<std::mutex> lock(g_host.timer_lock);
        g_host.timer_deadline = deadline;
        g_host.timer_period = deadline ? period : 0;
    }
    g_host.timer_cv.notify_one();
}

void idle_wait(uint64_t deadline)
{
    uint64_t wait = 1000000000ull;
    if (deadline) {
        const uint64_t now = now_ns(CLOCK_MONOTONIC);
        if (deadline <= now) return;
        wait = std::min(wait, deadline - now);
    }
    if (g_host.pending.load(std::memory_order_acquire)) return;
    timespec ts{static_cast<time_t>(wait / 1000000000ull), static_cast<long>(wait % 1000000000ull)};
    syscall(SYS_futex, reinterpret_cast<uint32_t*>(&g_host.pending), FUTEX_WAIT_PRIVATE, 0, &ts, nullptr, 0);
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

void log_text(const char* text, uint64_t len) { write_all(2, text, len); }

int64_t random_bytes(void* buf, uint64_t len)
{
    uint64_t done = 0;
    while (done < len) {
        const ssize_t n = getrandom(static_cast<char*>(buf) + done, len - done, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return -errno;
        done += static_cast<uint64_t>(n);
    }
    return static_cast<int64_t>(len);
}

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

int64_t engine_init(van_bridge_translate_fn translate)
{
    if (g_host.engine || !translate) return -EINVAL;
    g_host.translate = translate;
    g_host.engine = van_engine_create(nullptr);
    if (!g_host.engine) return -ENOMEM;
    g_host.cpu = van_cpu_create(g_host.engine);
    g_host.engine_stack = make_stack(kEngineStack);
    if (!g_host.cpu || !g_host.engine_stack) return -ENOMEM;
    return 0;
}

void* engine_aspace_create(void* mm) { return van_aspace_create(g_host.engine, &kMmuOps, mm); }

void engine_aspace_destroy(void* aspace)
{
    auto* as = static_cast<van_aspace*>(aspace);
    if (!as) return;
    if (g_host.selected == as) {
        van_cpu_set_aspace(g_host.cpu, nullptr);
        g_host.selected = nullptr;
    }
    van_aspace_destroy(as);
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
    auto* as = static_cast<van_aspace*>(aspace);
    if (g_host.selected != as) {
        van_cpu_set_aspace(g_host.cpu, as);
        g_host.selected = as;
    }
    RunArgs a{static_cast<van_cpu_state*>(regs), budget, step != 0, 0, {}};
    g_host.in_guest.store(true, std::memory_order_release);
    // an interrupt raised before the run ends it at once
    if (g_host.pending.load(std::memory_order_acquire)) van_cpu_post(g_host.cpu, VAN_PENDING_IRQ);
    van_call_on_stack(&a, run_on_engine_stack, g_host.engine_stack);
    g_host.in_guest.store(false, std::memory_order_release);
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

void set_error(char* error, uint64_t size, const char* what)
{
    if (error && size) std::snprintf(error, size, "%s", what);
}

int64_t dev_init(const char* options, uint64_t page_size, char* error, uint64_t error_size)
{
    if (van_um_host_abi_version() != VAN_UM_HOST_ABI_VERSION) {
        set_error(error, error_size, "the runtime's device ABI does not match");
        return -EPROTO;
    }
    g_host.device_stack = make_stack(kDeviceStack);
    if (!g_host.device_stack) {
        set_error(error, error_size, "no stack for the device runtime");
        return -ENOMEM;
    }
    const van_um_host_init_args args{VAN_UM_HOST_ABI_VERSION, sizeof(van_um_host_init_args), options,
                                     g_host.base, g_host.ram_end, static_cast<uint32_t>(page_size),
                                     VAN_UM_MODE_ENGINE};
    int ret = -1;
    on_device_stack([&] { ret = van_um_host_init(&args, error, error_size); });
    if (ret) return -EINVAL;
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
    return ret ? -EINVAL : 0;
}

void dev_stop() { on_device_stack([] { van_um_host_stop(); }); }
uint64_t dev_region_count() { return van_um_host_mmio_region_count(); }

int64_t dev_region(uint64_t index, van_bridge_region* out)
{
    van_um_host_region r{};
    if (index > UINT32_MAX || van_um_host_mmio_region(static_cast<uint32_t>(index), &r)) return -EINVAL;
    *out = van_bridge_region{r.base, r.size, r.name};
    return 0;
}

int64_t dev_mmio_map(uint64_t phys, uint64_t size, uint64_t* handle)
{
    return van_um_host_mmio_map(phys, size, handle) ? -EINVAL : 0;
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
int64_t dev_irq_retrigger(uint64_t line) { return van_um_host_irq_retrigger(static_cast<uint32_t>(line)) ? -EINVAL : 0; }

int64_t dev_irq_set_trigger(uint64_t line, uint64_t trigger)
{
    return van_um_host_irq_set_trigger(static_cast<uint32_t>(line), static_cast<uint32_t>(trigger)) ? -EINVAL : 0;
}

int64_t dev_devmem_lookup(uint64_t phys, van_bridge_devmem* out)
{
    van_um_host_devmem m{};
    if (van_um_host_devmem_lookup(phys, &m)) return -EINVAL;
    *out = van_bridge_devmem{m.host, m.size, m.prot};
    return 0;
}

uint64_t dev_devmem_generation() { return van_um_host_devmem_generation(); }
uint64_t dev_devmem_enter() { return van_um_host_devmem_enter(); }
void dev_devmem_leave() { van_um_host_devmem_leave(); }

// ---- vCPUs ----

int64_t vcpu_start(uint64_t, void (*)(uint64_t), void*) { return -ENOSYS; }

void vcpu_kick(uint64_t cpu)
{
    if (cpu == 0) wake_vcpu();
}

// ---- faults of kernel code ----

void set_fault_hook(van_bridge_fault_fn hook) { g_host.fault_hook.store(hook, std::memory_order_release); }

// A record of the signal frame's __reserved area (Linux arm64:
// fpsimd_context, esr_context, ...), or null
uint8_t* frame_record(ucontext_t* uc, uint32_t want, uint32_t min_size)
{
    auto* p = reinterpret_cast<uint8_t*>(uc->uc_mcontext.__reserved);
    const size_t total = sizeof(uc->uc_mcontext.__reserved);
    for (size_t off = 0; off + 8 <= total;) {
        uint32_t magic = 0, size = 0;
        std::memcpy(&magic, p + off, 4);
        std::memcpy(&size, p + off + 4, 4);
        if (magic == 0 || size < 8 || off + size > total) break;
        if (magic == want && size >= min_size) return p + off;
        off += size;
    }
    return nullptr;
}

constexpr uint32_t kEsrMagic = 0x45535201, kFpsimdMagic = 0x46508001;
// fpsimd_context: head (8), fpsr (4), fpcr (4), vregs[32] (16 each)
constexpr uint32_t kFpsimdSize = 8 + 4 + 4 + 32 * 16;

void on_fault(int sig, siginfo_t* si, void* ctx)
{
    auto* uc = static_cast<ucontext_t*>(ctx);
    auto& mc = uc->uc_mcontext;
    const uint64_t text = reinterpret_cast<uint64_t>(g_host.base);
    const van_bridge_fault_fn hook = g_host.fault_hook.load(std::memory_order_acquire);
    if (hook && pthread_equal(pthread_self(), g_host.vcpu_thread) && mc.pc >= text &&
        mc.pc - text < g_host.text_end) {
        van_bridge_fault f{};
        f.pc = mc.pc;
        f.addr = reinterpret_cast<uint64_t>(si->si_addr);
        f.sp = mc.sp;
        std::memcpy(f.x, mc.regs, sizeof(f.x));
        if (const uint8_t* esr = frame_record(uc, kEsrMagic, 16)) std::memcpy(&f.esr, esr + 8, 8);
        uint8_t* fp = frame_record(uc, kFpsimdMagic, kFpsimdSize);
        if (fp) {
            uint32_t fpsr = 0, fpcr = 0;
            std::memcpy(&fpsr, fp + 8, 4);
            std::memcpy(&fpcr, fp + 12, 4);
            f.fpsr = fpsr;
            f.fpcr = fpcr;
            std::memcpy(f.v, fp + 16, sizeof(f.v));
        }
        if (hook(&f) == 0) {
            mc.pc = f.pc;
            mc.sp = f.sp;
            // every register but the platform register, which is the host's
            for (int i = 0; i < 31; i++)
                if (i != 18) mc.regs[i] = f.x[i];
            if (fp) std::memcpy(fp + 16, f.v, sizeof(f.v));
            return;
        }
    }
    // not a fault the kernel handles: the default action, at once
    signal(sig, SIG_DFL);
}

bool install_fault_handler(std::string* why)
{
    stack_t ss{};
    ss.ss_size = kSignalStack;
    ss.ss_sp = make_stack(kSignalStack);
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

bool read_file(const std::string& path, std::vector<uint8_t>& out, std::string* why)
{
    const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) != 0) {
        if (fd >= 0) ::close(fd);
        return why && (*why = path + ": " + std::strerror(errno), false);
    }
    out.resize(static_cast<size_t>(st.st_size));
    size_t done = 0;
    while (done < out.size()) {
        const ssize_t n = ::read(fd, out.data() + done, out.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ::close(fd);
            return why && (*why = path + ": short read", false);
        }
        done += static_cast<size_t>(n);
    }
    ::close(fd);
    return true;
}

uint8_t* reserve_window(uint64_t size, uint64_t page, std::string* why)
{
    // with room to align the base to the host page
    const uint64_t len = size + page;
    void* p = mmap(reinterpret_cast<void*>(kWindowHint), len, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED)
        p = mmap(reinterpret_cast<void*>(kWindowHint), len, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) return why && (*why = "cannot reserve the window", false), nullptr;
    const uint64_t base = (reinterpret_cast<uint64_t>(p) + page - 1) & ~(page - 1);
    if (base < kUserTop) {
        munmap(p, len);
        if (why) *why = "the window lies below the kernel's user address space's end";
        return nullptr;
    }
    return reinterpret_cast<uint8_t*>(base);
}

bool load(const van_kernel_host_options& o, std::string* why)
{
    const uint64_t system_page = static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    uint64_t page = o.host_page_size ? o.host_page_size : system_page;
    if (page < system_page || (page & (page - 1)))
        return why && (*why = "the host page size must be a power of two of at least the system's", false);
    g_host.host_page = page;
    g_host.cmdline = o.cmdline ? o.cmdline : "";

    std::vector<uint8_t> file;
    if (!o.image || !read_file(o.image, file, why)) return false;
    Image image;
    std::string reason;
    if (!parse_image(file.data(), file.size(), page, image, &reason))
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
    g_host.text_end = image.text_end;
    g_host.entry = image.entry;
    g_host.mem_start = image.mem_start;
    g_host.ram_end = ram;
    g_host.window_size = ram + vmalloc;
    g_host.base = reserve_window(g_host.window_size, page, why);
    if (!g_host.base) return false;

    // the text, read-only and executable, from the image file
    const int fd = ::open(o.image, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return why && (*why = std::string(o.image) + ": " + std::strerror(errno), false);
    void* t = mmap(g_host.base, image.text_end, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, fd, 0);
    ::close(fd);
    if (t == MAP_FAILED) return why && (*why = std::string("mapping the text: ") + std::strerror(errno), false);

    // RAM from the first writable page: one shared memory file
    g_host.ram_fd = memfd_create("van-ram", MFD_CLOEXEC);
    if (g_host.ram_fd < 0 || ftruncate(g_host.ram_fd, static_cast<off_t>(ram - image.mem_start)) != 0)
        return why && (*why = std::string("RAM: ") + std::strerror(errno), false);
    void* r = mmap(g_host.base + image.mem_start, ram - image.mem_start, PROT_READ | PROT_WRITE,
                   MAP_SHARED | MAP_FIXED, g_host.ram_fd, 0);
    if (r == MAP_FAILED) return why && (*why = std::string("mapping RAM: ") + std::strerror(errno), false);

    place_writable(image, file.data(), g_host.base);

    van_bridge& b = g_host.bridge;
    b.magic = VAN_BRIDGE_MAGIC;
    b.abi_version = VAN_BRIDGE_ABI_VERSION;
    b.size = sizeof(b);
    b.host_page_size = page;
    b.window_base = reinterpret_cast<uint64_t>(g_host.base);
    b.window_size = g_host.window_size;
    b.mem_start = image.mem_start;
    b.ram_end = ram;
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
    // only the synchronous fault signals reach the vCPU
    sigset_t set;
    sigfillset(&set);
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP}) sigdelset(&set, s);
    pthread_sigmask(SIG_SETMASK, &set, nullptr);
    if (!install_fault_handler(&a->error)) {
        a->result = -1;
        return nullptr;
    }
    a->result = a->entry(&g_host.bridge);
    return nullptr;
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
    if (g_host.base) {
        set_error(error, error_size, "a kernel ran in this process already");
        return -1;
    }
    if (!load(*options, &why)) {
        set_error(error, error_size, why.c_str());
        return -1;
    }
    g_host.timer_thread = van::runtime::start_host_thread(timer_loop);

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
    {
        std::lock_guard<std::mutex> lock(g_host.timer_lock);
        g_host.timer_stop = true;
    }
    g_host.timer_cv.notify_one();
    g_host.timer_thread.join();

    char line[256];
    const int len = std::snprintf(
        line, sizeof(line), "van-kernel: window calls: %llu map, %llu unmap, %llu protect, %llu discard; %llu refused\n",
        static_cast<unsigned long long>(g_host.maps.load()), static_cast<unsigned long long>(g_host.unmaps.load()),
        static_cast<unsigned long long>(g_host.protects.load()),
        static_cast<unsigned long long>(g_host.discards.load()),
        static_cast<unsigned long long>(g_host.refused.load()));
    if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    return result;
}

extern "C" int van_kernel_host_get_stats(struct van_kernel_host_stats* out)
{
    if (!out || out->size < sizeof(*out)) return -1;
    out->maps = g_host.maps.load();
    out->unmaps = g_host.unmaps.load();
    out->protects = g_host.protects.load();
    out->discards = g_host.discards.load();
    out->refused = g_host.refused.load();
    return 0;
}
