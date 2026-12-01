// SPDX-License-Identifier: GPL-2.0-or-later
//
// The host of the freestanding kernel (van/kernel_host.h), the part every
// host shares: the bridge table's slots (van/kernel_bridge.h) with their
// host-page checks and counts, the engine, the device runtime, the vCPU
// carrier threads and the handler of synchronous faults in kernel code.
// The kernel runs on one carrier thread per vCPU (vCPU 0's runs the entry
// point, vcpu_start() starts the others); the timer and the device
// runtime's threads raise interrupts as bits in a vCPU's pending word and
// wake it (its idle wait, the engine's pending bit for a run). A watchdog
// thread reports a vCPU that stopped taking them (a stall).
//
// Every vCPU has its own engine state (TLBs, return ring), engine stack and
// device-model stack; translations are shared per address space. A TLB
// flush is a shootdown of the address space alone: the flushing vCPU holds
// new runs of that space off, stops the vCPUs inside a run of it
// (VAN_PENDING_STOP) and waits until they left, has the engine check the
// range's translations again and records the range in the space's flush
// log under a new generation; every vCPU drops the logged ranges from its
// TLB bank of the space before its next run of it (each vCPU knows the
// generation its bank has seen), so vCPUs that do not run the space are
// neither stopped nor held.
//
// The guest's monotonic clock leaves out the time the host process was
// suspended (guest_clock.h; a heartbeat thread watches for gaps), the
// timers' deadlines are on that clock, and the kernel learns what was left
// out and how long the host's system slept, which the host's monotonic
// clock leaves out (time_suspended, VAN_BRIDGE_PENDING_RESUMED). A vCPU's
// hints set its thread's scheduling class (vcpu_qos.h). Read-only files
// (the disks of the runtime's host windows) are mapped in the files area
// after RAM, which the kernel reserves (KernelServices); its size is the
// option file's read-only disks, found before the window is made.
//
// What differs between hosts is kernel_host_platform.h's: on Linux the
// text is mapped from the image file and RAM is a shared memory file
// (kernel_host_linux.cpp); on Darwin the text is an alias of the signed
// section of a kernel package and RAM a memory entry
// (kernel_host_darwin.cpp). With a host page size of 16 KiB every map,
// unmap, protect and discard is refused unless it is in whole 16 KiB
// pages, as an Apple host requires. With engine_profile the engine
// counts block entries and the host each vCPU's runs' exits and times,
// logged (merged over the vCPUs) and written as hot-set files
// (engine/tools/hotset.h) at boot completion and when the kernel returns.
//
// A run ends with every carrier gone, the device runtime stopped and
// destroyed, the engine destroyed and the window's RAM freed, so the
// kernel may run again in the process (an in-process reboot, a boot after
// a stop), on as many vCPUs as that run asks for: the window is reused when
// its reservation holds the run's layout (the same image, host page and
// placement), with RAM made anew and the image's writable segments placed
// again. A stop request makes every vCPU park at its next idle wait, engine
// run or timer change (none of them holds a host lock); once all of them
// are parked at once, no kernel code runs and each one leaves the kernel (a
// jump back to its carrier's start). The kernel's fatal end (a panic) on a
// vCPU outside an engine run ends the run the same way, with the panic as
// its error; elsewhere it ends the process. A pause request parks every
// vCPU at the same stop points; once all of them are parked at once they
// stay there (no kernel code runs) until the resume, and the guest's
// clock, the timer, the heartbeat and the watchdog stand still with them.
#include "van/kernel_host.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "guest_clock.h"
#include "hotset.h"
#include "kernel_cmdline.h"
#include "kernel_host_platform.h"
#include "kernel_image.h"
#include "native_hooks.h"
#include "vcpu_qos.h"
#include "van/engine.h"
#include "van/kernel_bridge.h"
#include "van/runtime/config.h"
#include "van/runtime/device_memory.h"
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
static_assert(VAN_BRIDGE_MAX_CPUS <= DeviceMemory::kRunSlots);

constexpr uint64_t kDefaultVmalloc = 4ull << 30;
constexpr size_t kVcpuStack = 8u << 20;
constexpr size_t kEngineStack = 512u << 10;
constexpr size_t kDeviceStack = 1u << 20;
constexpr size_t kSignalStack = 256u << 10;
constexpr unsigned kMaxVcpus = VAN_BRIDGE_MAX_CPUS;
constexpr uint64_t kStride = VAN_BRIDGE_PENDING_STRIDE;
constexpr int kQosClasses = 5;

// A vCPU's run state for TLB shootdowns: kRunning while its thread is in an
// engine run (or entering one)
constexpr uint64_t kRunning = 1;
// The flush log of an address space: the ranges of its last kFlushLog
// shootdowns; a vCPU further behind drops all of its bank of the space
constexpr uint64_t kFlushLog = 16;
// The address spaces whose bank generation a vCPU remembers (more than the
// engine's TLB banks per vCPU, so every bank it keeps is among them)
constexpr int kSyncedSpaces = 8;
constexpr uint64_t kUnknownGen = ~0ull;
// A shootdown or a run waits this long (guest time) before it reports
// itself, and gives up the process after kShootdownFatalNs
constexpr uint64_t kShootdownReportNs = 5'000'000'000ull;
constexpr uint64_t kShootdownFatalNs = 120'000'000'000ull;

// One vCPU: its carrier thread, its engine state, and what the shootdown,
// the timer and the watchdog know of it
struct alignas(128) Vcpu {
    // the carrier thread: pthread_create()'s (for the join), and as it
    // recorded itself before it installed handlers (pthread_create() may
    // store its thread only after the thread runs: Darwin), which the
    // fault handler reads
    pthread_t thread{};
    std::atomic<pthread_t> self{};
    std::atomic<bool> known{false};
    std::atomic<bool> started{false};  // vcpu_start() (or the entry) took it
    std::atomic<bool> alive{false};    // the carrier runs the kernel's entry
    std::atomic<bool> done{false};     // its entry returned, or it left the kernel
    void (*entry)(uint64_t) = nullptr;
    // where the carrier leaves the kernel to on a stop request (its own
    // thread only)
    sigjmp_buf leave;
    bool can_leave = false;

    // the engine (made by vCPU 0's engine_init, gone at the end of the run;
    // read by the threads that wake the vCPU)
    std::atomic<van_cpu*> cpu{nullptr};
    char* engine_stack = nullptr;
    std::atomic<van_aspace*> selected{nullptr};
    std::atomic<uint64_t> run_state{0};
    std::atomic<bool> in_guest{false};
    // the flush generations the vCPU's TLB banks have seen, by address
    // space id, least recently run first out (its own thread only)
    struct Synced {
        uint64_t id = 0, gen = kUnknownGen, used = 0;
    } synced[kSyncedSpaces];
    uint64_t synced_clock = 0;
    std::atomic<uint64_t> tlb_catchups{0};  // logged ranges it dropped before a run (owner writes)
    std::atomic<uint64_t> runs{0};          // engine runs of guest code (owner writes)
    uint64_t native_samples = 0;            // native-code samples it took (its own thread)
    uint64_t native_sample_ns = 0;          // ... and the time it spent taking them

    // the device models' stack (only this vCPU's thread uses it)
    char* device_stack = nullptr;
    bool on_device_stack = false;
    // the carrier's signal stack (the fault handler's), kept for the
    // carriers of later runs like the stacks above
    char* signal_stack = nullptr;

    // the timer's deadline and period on the guest's clock (0: disarmed),
    // under Host::timer_lock
    uint64_t timer_deadline = 0, timer_period = 0;

    // what the stall watchdog watches: the times the pending word went
    // from zero to nonzero, the vCPU's beats (the clock, the timer, the
    // idle wait, the end of an engine run) and the guest pc of the run in
    // progress
    std::atomic<uint64_t> raises{0}, beats{0}, run_pc{0};

    // the vCPU's hint and its thread's scheduling class (set from the
    // hints unless qos_map is off); guest time in each class (VcpuQos
    // order) up to the last change
    std::atomic<uint64_t> hint{~0ull}, qos_changes{0};
    int qos = -1;
    std::atomic<uint64_t> qos_ns[kQosClasses]{};
    std::atomic<uint64_t> qos_since{0};
    std::atomic<int> qos_now{-1};

    // the engine's profile or stats: the runs' exits by kind, the time in
    // engine runs and in the idle wait, and the engine's counters as of the
    // end of the last run (van_stats as words), written by this vCPU's
    // thread and read by the report on any thread
    struct Profile {
        std::atomic<uint64_t> exits[16]{};
        std::atomic<uint64_t> engine_ns{0}, idle_ns{0};
        std::atomic<uint64_t> counters[sizeof(van_stats) / sizeof(uint64_t)]{};
    } prof;
};
static_assert(sizeof(van_stats) % sizeof(uint64_t) == 0);

// An address space of the kernel (the bridge's opaque aspace): the
// engine's, its id and its shootdowns' flush log. flushing counts the
// shootdowns of it in progress (a run of it starts only when none is);
// gen counts the shootdowns done, the last kFlushLog of whose ranges the
// log holds (under log_lock)
struct HostAspace {
    van_aspace* as = nullptr;
    void* mm = nullptr;  // the kernel's, the page provider's context
    uint64_t id = 0;
    std::atomic<uint64_t> flushing{0};
    std::atomic<uint64_t> gen{0};
    std::mutex log_lock;
    struct Range {
        uint64_t va, len;
    } log[kFlushLog]{};
    HostAspace *prev = nullptr, *next = nullptr;  // the host's list (Host::aspaces_lock)
};

// Adds to a counter only its owner writes
void add_to(std::atomic<uint64_t>& c, uint64_t n) { c.store(c.load(std::memory_order_relaxed) + n, std::memory_order_relaxed); }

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
    std::string cmdline;
    std::vector<uint8_t> initrd;

    // set by each run's load; read by van_kernel_host_get_stats() on any thread
    std::atomic<unsigned> ncpus{1};
    Vcpu vcpus[kMaxVcpus];

    // the engine
    van_engine* engine = nullptr;
    van_bridge_translate_fn translate = nullptr;
    std::atomic<uint64_t> shootdowns{0}, shootdown_stops{0};
    // the kernel's address spaces (freed with the engine at the end of a
    // run), and the next id (never reused in the process)
    std::mutex aspaces_lock;
    HostAspace* aspaces = nullptr;
    std::atomic<uint64_t> next_aspace_id{1};
    // the files the kernel named for the profile (engine_map_file), by
    // their id (van::hotset::path_id of the path); for the hot-set files
    std::mutex file_names_lock;
    std::map<uint64_t, std::string> file_names;

    // the engine's profile (engine_profile) or stats (engine_stats): the
    // directory of its hot-set files, and the report asked for at boot
    // completion, made at the next run of any vCPU; the counts are each
    // vCPU's (Vcpu::prof), merged in the report
    std::string profile_dir;
    bool stats = false;  // engine_stats, or engine_profile
    // native units (engine_units; Mac and Linux): the page set, the map and
    // the tier that owns the units' code (outlives the engine)
    std::string units_path, units_map;
    void* units = nullptr;
    // the in-process guest's native-code pipeline (options.native), or null
    van::runtime::native::Hooks* native = nullptr;
    uint64_t profile_start = 0;
    std::atomic<bool> profile_due{false};

    std::atomic<van_bridge_fault_fn> fault_hook{nullptr};

    // the window calls (mem_*) the kernel made, and how many were refused
    std::atomic<uint64_t> maps{0}, unmaps{0}, protects{0}, discards{0}, refused{0};

    std::atomic<bool> entered{false};  // vCPU 0 called the kernel's entry
    // the kernel's text [fault_text, fault_text + fault_text_size) for the
    // fault handler, which any thread runs, also while a load writes base
    // and text_end: set by each load once the text is in place
    std::atomic<uint64_t> fault_text{0}, fault_text_size{0};
    uint64_t stall_ns = 0;
    std::atomic<uint64_t> stalls{0}, stall_pc{~0ull};

    bool qos_map = true;

    // the platform timer serves every vCPU's timer: armed at the earliest
    // deadline
    std::mutex timer_lock;

    // the window's reservation (window_size is the run's layout in it,
    // from its base), for a later run in the process, and whether its RAM
    // exists (from a load to the end of the run)
    uint64_t reserved_size = 0;
    bool layout_low = false;  // the window placed as on an iPhone (low_window)
    std::string image_path;   // the image of the window's text
    bool ram_live = false;
    // the log sink (options): null for standard error
    void (*log)(void*, const char*, uint64_t) = nullptr;
    void* log_opaque = nullptr;
    // a run in progress and a stop asked for (both changed under
    // Stop::lock); a run whose carriers did not all end leaves running set
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    // a pause asked for (changed under Stop::lock), and the pause holding:
    // every vCPU parked, the clock, the timer, the heartbeat and the
    // watchdog still (van_kernel_host_pause() to van_kernel_host_resume())
    std::atomic<bool> pause_requested{false};
    std::atomic<bool> paused{false};
    // the vCPUs in pause_point() now (the statistics' pause_parked)
    std::atomic<unsigned> pause_parked{0};
    // the platform timer stays disarmed while paused (timer_lock)
    bool timer_held = false;
};

Host g_host;

// The pending words of the vCPUs (the bridge's pending[], a cache line
// apart)
alignas(128) std::atomic<uint64_t> g_pending[kMaxVcpus * kStride];

std::atomic<uint64_t>& pending_of(unsigned cpu) { return g_pending[cpu * kStride]; }

// The vCPU this carrier thread runs (-1 on other threads); set before the
// kernel runs on it. Not for signal handlers: they use vcpu_of_thread().
thread_local int t_vcpu = -1;

// The vCPU whose carrier the calling thread is, or -1 (async-signal-safe)
int vcpu_of_thread()
{
    const pthread_t me = pthread_self();
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        const Vcpu& v = g_host.vcpus[i];
        if (v.known.load(std::memory_order_acquire) && pthread_equal(me, v.self.load(std::memory_order_relaxed)))
            return static_cast<int>(i);
    }
    return -1;
}

bool valid_cpu(uint64_t cpu) { return cpu < g_host.ncpus; }

// A sign of life of a vCPU (only its own thread calls it)
void beat(Vcpu& v) { v.beats.store(v.beats.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed); }

void beat_self()
{
    if (t_vcpu >= 0) beat(g_host.vcpus[t_vcpu]);
}

void set_error(char* error, uint64_t size, const char* what)
{
    if (error && size) std::snprintf(error, size, "%s", what);
}

// ---- interrupts ----

void wake_vcpu(unsigned cpu)
{
    Vcpu& v = g_host.vcpus[cpu];
    if (v.cpu) van_cpu_post(v.cpu, VAN_PENDING_IRQ);
    plat::wake_word(&pending_of(cpu));
}

void raise(unsigned cpu, uint64_t bits)
{
    if (pending_of(cpu).fetch_or(bits, std::memory_order_acq_rel) == 0)
        g_host.vcpus[cpu].raises.fetch_add(1, std::memory_order_relaxed);
    wake_vcpu(cpu);
}

void kick_from_devices(void*) { raise(0, VAN_BRIDGE_PENDING_DEVICE); }

void log_text(const char* text, uint64_t len);
void log_line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// ---- stopping ----

// A stop request (van_kernel_host_request_stop()): every vCPU parks at its
// next stop point (idle wait, engine run, timer change: no host lock held)
// and waits there kParkWaitNs for the others; once every vCPU that runs
// the kernel is parked, no kernel code runs anywhere and each leaves the
// kernel. A vCPU that waited in vain goes back to the kernel (another one
// may need it: an IPI to answer, a kernel lock it holds) and parks again
// at its next stop point. kStopLateNs after the request a vCPU leaves at
// its stop point without waiting for the others; the run gives up on a
// carrier that has not left kStopGiveUpNs after the request.
constexpr uint64_t kParkWaitNs = 2'000'000ull;
constexpr uint64_t kStopLateNs = 20'000'000'000ull;
constexpr uint64_t kStopGiveUpNs = 30'000'000'000ull;

struct Stop {
    std::mutex lock;
    std::condition_variable cv;
    uint64_t requested_at = 0;  // the host's monotonic clock
    unsigned parked = 0;
    bool leave = false;  // every vCPU parked at once: all leave
    // the end of vCPU 0's carrier, for the run's wait, and the run's end
    // after every carrier ended
    bool v0_done = false;
    bool ending = false;
};

Stop g_stop;

// vCPUs that run the kernel: started, and neither returned from their
// entry nor left it (Stop::lock held)
unsigned vcpus_in_kernel()
{
    unsigned n = 0;
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        const Vcpu& v = g_host.vcpus[i];
        n += v.started.load(std::memory_order_acquire) && !v.done.load(std::memory_order_acquire);
    }
    return n;
}

// A pause request (van_kernel_host_pause()): every vCPU parks at its next
// stop point, as for a stop, and waits there kParkWaitNs for the others;
// once every vCPU that runs the kernel is parked at once the pause holds
// and each one stays parked, running no kernel code, until the resume or a
// stop request (which it then takes at the same stop point). A vCPU that
// waited in vain goes back to the kernel and parks again at its next stop
// point. The pause's caller waits at most its timeout for the hold and
// otherwise takes the request back (the guest runs on). Under Stop::lock.
// `parked` counts across requests: a vCPU of the last hold that has not
// left its stop point since the resume is parked for a request that comes
// meanwhile (it sees the new hold when it wakes, and stays).
struct Pause {
    unsigned parked = 0;       // vCPUs parked at their stop points now
    unsigned parked_most = 0;  // the most at once since the request
    bool held = false;         // every vCPU parked at once: all stay
    uint64_t asked_at = 0;     // the host's monotonic clock
    uint64_t held_at = 0;
};

Pause g_pause;

// Serializes van_kernel_host_pause() and van_kernel_host_resume()
std::mutex g_pause_calls;

// The pause holds once every vCPU in the kernel is parked (Stop::lock held)
void hold_if_all_parked()
{
    if (g_pause.held || !g_host.pause_requested.load(std::memory_order_relaxed) ||
        g_host.stop_requested.load(std::memory_order_relaxed))
        return;
    const unsigned in_kernel = vcpus_in_kernel();
    if (!in_kernel || g_pause.parked < in_kernel) return;
    g_pause.held = true;
    g_pause.held_at = plat::monotonic_ns();
    g_stop.cv.notify_all();
}

// The calling carrier at a stop point while a pause is asked for: parked
// until the pause holds and ends (resume, stop), or kParkWaitNs in vain
void pause_point()
{
    std::unique_lock<std::mutex> lk(g_stop.lock);
    if (!g_host.pause_requested.load(std::memory_order_relaxed) ||
        g_host.stop_requested.load(std::memory_order_relaxed))
        return;
    g_pause.parked++;
    g_host.pause_parked.fetch_add(1, std::memory_order_relaxed);
    g_pause.parked_most = std::max(g_pause.parked_most, g_pause.parked);
    hold_if_all_parked();
    if (!g_pause.held)
        g_stop.cv.wait_for(lk, std::chrono::nanoseconds(kParkWaitNs), [] {
            return g_pause.held || !g_host.pause_requested.load(std::memory_order_relaxed) ||
                   g_host.stop_requested.load(std::memory_order_relaxed);
        });
    if (g_pause.held)
        g_stop.cv.wait(lk, [] { return !g_pause.held || g_host.stop_requested.load(std::memory_order_relaxed); });
    g_pause.parked--;
    g_host.pause_parked.fetch_sub(1, std::memory_order_relaxed);
}

// Parks the calling vCPU; true when it is to leave the kernel
bool park()
{
    std::unique_lock<std::mutex> lk(g_stop.lock);
    if (g_stop.leave || plat::monotonic_ns() - g_stop.requested_at >= kStopLateNs) return true;
    if (++g_stop.parked >= vcpus_in_kernel()) {
        g_stop.leave = true;
        g_stop.cv.notify_all();
        return true;
    }
    g_stop.cv.wait_for(lk, std::chrono::nanoseconds(kParkWaitNs), [] { return g_stop.leave; });
    if (g_stop.leave) return true;
    g_stop.parked--;
    return false;
}

// A stop point of the calling carrier (called before anything with a
// destructor lives in the caller's frame): leaves the kernel, back to the
// carrier's start, once the stop request's vCPUs are all parked
void leave_if_stopping()
{
    if (t_vcpu < 0) return;
    // a pause parks it here first (a stop asked for meanwhile goes on below)
    if (g_host.pause_requested.load(std::memory_order_acquire)) pause_point();
    if (!g_host.stop_requested.load(std::memory_order_acquire)) return;
    Vcpu& v = g_host.vcpus[t_vcpu];
    if (v.can_leave && park()) siglongjmp(v.leave, 1);
}

// Whether the calling carrier parked in vain at its stop point (it goes
// back to the kernel at once, to park again at its next one): a stop, or a
// pause that does not hold yet
bool parked_in_vain()
{
    return t_vcpu >= 0 && (g_host.stop_requested.load(std::memory_order_acquire) ||
                           g_host.pause_requested.load(std::memory_order_acquire));
}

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
    raise(0, VAN_BRIDGE_PENDING_RESUMED);
}

GuestClock g_clock(plat::monotonic_ns, on_suspended, plat::continuous_ns);

// Looks at the clock every GuestClock::kHeartbeat, so that a gap in it is a
// suspension of the process, and at the system's sleep
struct Heartbeat {
    std::mutex lock;
    std::condition_variable cv;
    bool stop = false;
    bool held = false;  // the guest is paused: no looks (its clock stands still)
    std::thread thread;
};

Heartbeat g_heartbeat;

void heartbeat_start()
{
    // a run before this one: its end to this start is no suspension
    g_clock.resume();
    {
        std::lock_guard<std::mutex> lock(g_heartbeat.lock);
        g_heartbeat.stop = false;
        g_heartbeat.held = false;
    }
    g_heartbeat.thread = van::runtime::start_host_thread([] {
        // ahead of the guest's work: a late look would be a suspension
        plat::set_thread_qos(VcpuQos::UserInitiated);
        std::unique_lock<std::mutex> lock(g_heartbeat.lock);
        while (!g_heartbeat.stop) {
            g_heartbeat.cv.wait_for(lock, std::chrono::nanoseconds(GuestClock::kHeartbeat));
            if (g_heartbeat.held) {
                // paused: no wake-up until the resume (the system's sleep
                // meanwhile is found at the next look)
                g_heartbeat.cv.wait(lock, [] { return g_heartbeat.stop || !g_heartbeat.held; });
                continue;
            }
            g_clock.watch();
        }
    });
}

void heartbeat_hold(bool held)
{
    {
        std::lock_guard<std::mutex> lock(g_heartbeat.lock);
        g_heartbeat.held = held;
    }
    g_heartbeat.cv.notify_all();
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

// ---- the vCPUs' timers, on the one platform timer ----

// Arms the platform timer at the earliest deadline of any vCPU (0: none);
// timer_lock held
void timer_rearm_locked()
{
    // paused: disarmed until the resume arms it again
    if (g_host.timer_held) {
        plat::timer_set(0, 0);
        return;
    }
    uint64_t next = 0;
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        const uint64_t d = g_host.vcpus[i].timer_deadline;
        if (d && (!next || d < next)) next = d;
    }
    plat::timer_set(next ? g_clock.to_host(next) : 0, 0);
}

// The platform timer's deadline passed (on its thread): every vCPU whose
// deadline the guest's clock has reached gets its timer bit; a periodic
// timer moves on by its period. A deadline the guest's clock has not
// reached (armed before a suspension) is armed again on the host time it
// has now.
void timer_expired()
{
    uint64_t fire = 0;  // a bit per vCPU
    {
        std::lock_guard<std::mutex> lock(g_host.timer_lock);
        const uint64_t now = g_clock.now();
        for (unsigned i = 0; i < g_host.ncpus; i++) {
            Vcpu& v = g_host.vcpus[i];
            if (!v.timer_deadline || now < v.timer_deadline) continue;
            fire |= 1ull << i;
            if (v.timer_period) {
                v.timer_deadline += v.timer_period;
                if (v.timer_deadline <= now) v.timer_deadline = now + v.timer_period;
            } else {
                v.timer_deadline = 0;
            }
        }
        timer_rearm_locked();
    }
    for (unsigned i = 0; fire; i++, fire >>= 1) {
        if (!(fire & 1)) continue;
        uint64_t bits = VAN_BRIDGE_PENDING_TIMER;
        if (g_host.vcpus[i].in_guest.load(std::memory_order_acquire)) bits |= VAN_BRIDGE_PENDING_TIMER_USER;
        raise(i, bits);
    }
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
    beat_self();
    return g_clock.now();
}

uint64_t time_realtime() { return plat::realtime_ns(); }

uint64_t time_suspended() { return g_clock.suspended(); }

void timer_set(uint64_t cpu, uint64_t deadline, uint64_t period)
{
    if (!valid_cpu(cpu)) return;
    leave_if_stopping();
    Vcpu& v = g_host.vcpus[cpu];
    beat_self();
    std::lock_guard<std::mutex> lock(g_host.timer_lock);
    v.timer_deadline = deadline;
    v.timer_period = deadline ? period : 0;
    timer_rearm_locked();
}

void idle_wait(uint64_t cpu, uint64_t deadline)
{
    if (!valid_cpu(cpu)) return;
    beat(g_host.vcpus[cpu]);
    leave_if_stopping();
    if (parked_in_vain()) return;
    uint64_t wait = 1000000000ull;
    if (deadline) {
        const uint64_t now = g_clock.now();
        if (deadline <= now) return;
        wait = std::min(wait, deadline - now);
    }
    std::atomic<uint64_t>& word = pending_of(static_cast<unsigned>(cpu));
    if (word.load(std::memory_order_acquire)) return;
    const uint64_t t0 = g_host.stats ? plat::monotonic_ns() : 0;
    plat::wait_word(&word, wait);
    if (g_host.stats) add_to(g_host.vcpus[cpu].prof.idle_ns, plat::monotonic_ns() - t0);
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

// ---- the kernel's fatal end ----
//
// A panic of the kernel ends its run, not the process, where that is safe
// (kernel_fatal()): the run's error is the panic's message, which the
// kernel's log line "Kernel panic - not syncing: <message>" gave, else the
// reason the kernel passed to fatal(). Written without a lock: the kernel
// logs from any vCPU, also from its fault hook (a signal handler).
constexpr std::string_view kPanicPrefix = "Kernel panic - not syncing: ";

struct KernelEnd {
    // the run's first panic line: 0 none, 1 being written, 2 written
    std::atomic<int> panic_state{0};
    char panic[200] = {};
    // a vCPU took the kernel's fatal end: 0 no, 1 being written, 2 the
    // reason is written
    std::atomic<int> fatal_state{0};
    char reason[200] = {};
};

KernelEnd g_end;

// Copies [text, text + len) up to its first line break into out (a C
// string)
void copy_line(char* out, size_t size, const char* text, uint64_t len)
{
    size_t n = 0;
    while (n < len && text[n] != '\n' && n + 1 < size) {
        out[n] = text[n];
        n++;
    }
    out[n] = 0;
}

void note_panic(const char* text, uint64_t len)
{
    const std::string_view s(text, static_cast<size_t>(len));
    const size_t at = s.find(kPanicPrefix);
    if (at == std::string_view::npos) return;
    int none = 0;
    if (!g_end.panic_state.compare_exchange_strong(none, 1, std::memory_order_acq_rel)) return;
    const size_t from = at + kPanicPrefix.size();
    copy_line(g_end.panic, sizeof(g_end.panic), text + from, len - from);
    g_end.panic_state.store(2, std::memory_order_release);
}

void log_text(const char* text, uint64_t len)
{
    note_panic(text, len);
    if (g_host.log) g_host.log(g_host.log_opaque, text, len);
    else write_all(2, text, len);
}

void log_line(const char* fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    const int len = std::vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
}

int64_t random_bytes(void* buf, uint64_t len) { return plat::random_bytes(buf, len); }

// The host cannot go on: the process ends
[[noreturn]] void fatal(const char* reason, uint64_t len)
{
    static const char prefix[] = "van-kernel: fatal: ";
    write_all(2, prefix, sizeof(prefix) - 1);
    write_all(2, reason, len);
    abort();
}

// ---- the engine ----

// The engine's page provider: the kernel's, with the calling vCPU (the
// vCPU in whose run the engine asks)
int page_translate(void* ctx, uint64_t va, uint32_t access, van_page* page)
{
    void* host = nullptr;
    uint64_t prot = 0;
    if (t_vcpu < 0 || g_host.translate(static_cast<uint64_t>(t_vcpu), ctx, va, access, &host, &prot)) return -1;
    page->host = host;
    page->prot = static_cast<uint32_t>(prot);
    return 0;
}

const van_mmu_ops kMmuOps = {page_translate};

}  // namespace

#if VAN_UNITS_TIER
// units_tier.cpp
void* units_tier_load(van_engine* e, const std::string& path, const std::string& map, std::string* message);
void units_tier_destroy(void* tier);
#endif

namespace {

// The native-code pipeline's frames: guest RAM and the files area's mapped part
bool frame_readable(const void* page)
{
    const uint64_t p = reinterpret_cast<uint64_t>(page);
    if (p & 0xfff) return false;
    if (p >= addr_of(g_host.mem_start) && p < addr_of(g_host.ram_end)) return true;
    std::lock_guard<std::mutex> lock(g_host.files_lock);
    return p >= addr_of(g_host.ram_end) && p < addr_of(g_host.files_next);
}

// The engine's code_invalidated hook: the guest wrote code (IC IVAU)
void code_written(void* ctx, uint64_t, const void* host_page)
{
    static_cast<van::runtime::native::Hooks*>(ctx)->code_written(host_page);
}

int64_t engine_init(van_bridge_translate_fn translate)
{
    if (g_host.engine || !translate) return -plat::kEINVAL;
    g_host.translate = translate;
    van_engine_config cfg{};
    if (!g_host.profile_dir.empty()) cfg.flags |= VAN_ENGINE_F_PROFILE;
    if (g_host.native) {
        cfg.code_invalidated = code_written;
        cfg.hook_ctx = g_host.native;
    }
    g_host.engine = van_engine_create(&cfg);
    if (!g_host.engine) return -plat::kENOMEM;
#if VAN_UNITS_TIER
    if (!g_host.units_path.empty()) {
        std::string message;
        g_host.units = units_tier_load(g_host.engine, g_host.units_path, g_host.units_map, &message);
        log_text(message.data(), message.size());
    }
#endif
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        Vcpu& v = g_host.vcpus[i];
        v.cpu = van_cpu_create(g_host.engine);
        if (!v.engine_stack) v.engine_stack = plat::make_stack(kEngineStack);
        if (!v.cpu || !v.engine_stack) return -plat::kENOMEM;
        v.native_samples = 0;
        v.native_sample_ns = 0;
    }
    if (g_host.native) {
        van::runtime::native::Frames frames;
        frames.ram = reinterpret_cast<const uint8_t*>(addr_of(g_host.mem_start));
        frames.ram_size = g_host.ram_end - g_host.mem_start;
        frames.readable = frame_readable;
        g_host.native->engine_created(g_host.engine, g_host.ncpus, frames);
    }
    return 0;
}

// The end of a run (every carrier gone): the engine with the address
// spaces and vCPUs of the kernel, so the next run starts its own
void engine_end_run()
{
    van_engine_destroy(g_host.engine);
    g_host.engine = nullptr;
#if VAN_UNITS_TIER
    units_tier_destroy(g_host.units);
    g_host.units = nullptr;
#endif
    {
        std::lock_guard<std::mutex> lock(g_host.aspaces_lock);
        while (HostAspace* w = g_host.aspaces) {
            g_host.aspaces = w->next;
            delete w;
        }
    }
    {
        std::lock_guard<std::mutex> lock(g_host.file_names_lock);
        g_host.file_names.clear();
    }
    for (Vcpu& v : g_host.vcpus) {
        v.cpu = nullptr;
        v.selected.store(nullptr, std::memory_order_relaxed);
    }
    g_host.translate = nullptr;
}

void* engine_aspace_create(void* mm)
{
    auto* w = new (std::nothrow) HostAspace;
    if (!w) return nullptr;
    w->as = van_aspace_create(g_host.engine, &kMmuOps, mm);
    if (!w->as) {
        delete w;
        return nullptr;
    }
    w->mm = mm;
    w->id = g_host.next_aspace_id.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(g_host.aspaces_lock);
    w->next = g_host.aspaces;
    if (w->next) w->next->prev = w;
    g_host.aspaces = w;
    return w;
}

void engine_aspace_destroy(void* aspace)
{
    auto* w = static_cast<HostAspace*>(aspace);
    if (!w) return;
    // no vCPU runs it: forget it where it was the last one selected (the
    // engine deselects it too)
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        van_aspace* expected = w->as;
        g_host.vcpus[i].selected.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
    }
    van_aspace_destroy(w->as);
    std::lock_guard<std::mutex> lock(g_host.aspaces_lock);
    if (w->prev) w->prev->next = w->next;
    else g_host.aspaces = w->next;
    if (w->next) w->next->prev = w->prev;
    delete w;
}

// Waits (on the calling vCPU's thread) until cond() holds: spins, then
// yields; reports a wait of kShootdownReportNs and ends the process after
// kShootdownFatalNs of the guest's clock (a vCPU that never leaves its run)
template <typename Cond>
void wait_for(const char* what, unsigned other, Cond cond)
{
    for (int i = 0; i < 256; i++) {
        if (cond()) return;
#if defined(__aarch64__)
        __asm__ __volatile__("yield");
#endif
    }
    const uint64_t t0 = g_clock.now();
    bool reported = false;
    while (!cond()) {
        std::this_thread::yield();
        beat_self();
        const uint64_t waited = g_clock.now() - t0;
        if (!reported && waited >= kShootdownReportNs) {
            reported = true;
            log_line("van-kernel: vCPU %d has waited %llu ms for vCPU %u (%s)\n", t_vcpu,
                     static_cast<unsigned long long>(waited / 1000000ull), other, what);
        }
        if (waited >= kShootdownFatalNs) {
            char reason[160];
            const int n = std::snprintf(reason, sizeof(reason), "vCPU %d waited %llu s for vCPU %u (%s)\n", t_vcpu,
                                        static_cast<unsigned long long>(waited / 1000000000ull), other, what);
            fatal(reason, n > 0 ? static_cast<uint64_t>(n) : 0);
        }
    }
}

// A TLB shootdown of address space w, on vCPU cpu. While w->flushing is
// nonzero no vCPU enters a run of w (run_enter()); a vCPU in a run of w
// (it has w selected; its selection is stored before its run state) is
// stopped and waited for. The engine then checks the range's translations
// again before their next use (van_aspace_flush_tlb_deferred()), and the
// range goes into w's flush log under a new generation, which every vCPU
// applies to its own TLB bank of w before its next run of w (this one's
// included). The increment of flushing and the loads of the run states
// here, the run state's update and the loads of flushing and gen in
// run_enter() are sequentially consistent: a vCPU entering a run of w
// either sees the shootdown (and waits, then drops the range) or is seen
// running w (and is stopped). vCPUs running other address spaces, and
// those that keep a bank of w without running it, are left alone.
void engine_flush_tlb(uint64_t cpu, void* aspace, uint64_t va, uint64_t len)
{
    auto* w = static_cast<HostAspace*>(aspace);
    if (!w || !len) return;
    g_host.shootdowns.fetch_add(1, std::memory_order_relaxed);
    w->flushing.fetch_add(1, std::memory_order_seq_cst);
    bool stopped[kMaxVcpus] = {};
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        if (i == cpu) continue;
        Vcpu& v = g_host.vcpus[i];
        if ((v.run_state.load(std::memory_order_seq_cst) & kRunning) && v.cpu &&
            v.selected.load(std::memory_order_acquire) == w->as) {
            van_cpu_post(v.cpu, VAN_PENDING_STOP);
            stopped[i] = true;
        }
    }
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        if (!stopped[i]) continue;
        Vcpu& v = g_host.vcpus[i];
        wait_for("its engine run to end for a TLB shootdown", i,
                 [&v] { return !(v.run_state.load(std::memory_order_acquire) & kRunning); });
        g_host.shootdown_stops.fetch_add(1, std::memory_order_relaxed);
    }
    van_aspace_flush_tlb_deferred(w->as, va, len);
    {
        std::lock_guard<std::mutex> lock(w->log_lock);
        const uint64_t g = w->gen.load(std::memory_order_relaxed);
        w->log[g % kFlushLog] = {va, len};
        w->gen.store(g + 1, std::memory_order_seq_cst);
    }
    w->flushing.fetch_sub(1, std::memory_order_seq_cst);
}

// The generation vCPU v's TLB bank of w has seen (a slot of v.synced;
// kUnknownGen for a space it has not run lately)
uint64_t& synced_gen(Vcpu& v, const HostAspace* w)
{
    Vcpu::Synced* slot = &v.synced[0];
    for (Vcpu::Synced& s : v.synced) {
        if (s.id == w->id) {
            slot = &s;
            break;
        }
        if (s.used < slot->used) slot = &s;
    }
    if (slot->id != w->id) *slot = {w->id, kUnknownGen, 0};
    slot->used = ++v.synced_clock;
    return slot->gen;
}

// Drops from vCPU v's bank of w the ranges of the shootdowns of w its bank
// has not seen (all of the space's entries when it does not know, or the
// log no longer holds them); on v's thread, outside its runs
void tlb_catch_up(Vcpu& v, HostAspace* w, uint64_t& seen)
{
    HostAspace::Range ranges[kFlushLog];
    uint64_t n = 0, g;
    bool all = false;
    {
        std::lock_guard<std::mutex> lock(w->log_lock);
        g = w->gen.load(std::memory_order_relaxed);
        if (seen == kUnknownGen || g - seen > kFlushLog) all = true;
        else
            for (uint64_t k = seen; k < g; k++) ranges[n++] = w->log[k % kFlushLog];
    }
    if (all) {
        van_cpu_flush_tlb_range(v.cpu, w->as, 0, UINT64_MAX);
    } else {
        for (uint64_t k = 0; k < n; k++) van_cpu_flush_tlb_range(v.cpu, w->as, ranges[k].va, ranges[k].len);
        add_to(v.tlb_catchups, n);
    }
    seen = g;
}

// The kernel names the file an executable mapping maps (engine_profile)
void engine_map_file(void* aspace, uint64_t va, uint64_t len, uint64_t offset, const char* path, uint64_t path_len)
{
    auto* w = static_cast<HostAspace*>(aspace);
    if (!w || !path || !path_len || g_host.profile_dir.empty()) return;
    const std::string_view name(path, path_len);
    if (name.find('\n') != std::string_view::npos) return;
    const uint64_t id = van::hotset::path_id(name);
    {
        std::lock_guard<std::mutex> lock(g_host.file_names_lock);
        g_host.file_names.try_emplace(id, name);
    }
    van_aspace_map_file(w->as, va, len, id, offset);
}

void engine_unmap_file(void* aspace, uint64_t va, uint64_t len)
{
    auto* w = static_cast<HostAspace*>(aspace);
    if (w && len && !g_host.profile_dir.empty()) van_aspace_unmap_file(w->as, va, len);
}

void engine_flush_cpu_tlb(uint64_t cpu)
{
    if (valid_cpu(cpu)) van_cpu_flush_tlb(g_host.vcpus[cpu].cpu);
}

void engine_invalidate_code(void* host, uint64_t len)
{
    van_engine_invalidate_code(g_host.engine, host, len);
    if (g_host.native && t_vcpu >= 0) g_host.native->frames_changed(static_cast<unsigned>(t_vcpu), host, len);
}

struct RunArgs {
    van_cpu* cpu;
    van_cpu_state* st;
    uint64_t budget;
    bool step;
    uint32_t kind;
    van_exit ex;
    unsigned vcpu;
    void* mm;  // the space's, for the native-code sample (null: none)
};

// The native-code pipeline's sample of an IRQ or budget exit: the frame of
// the guest pc's page (the kernel's page walk, still in the run state, so a
// shootdown of the space waits for it as for the engine's own walks)
void native_sample(RunArgs* a)
{
    Vcpu& v = g_host.vcpus[a->vcpu];
    const uint64_t t0 = plat::monotonic_ns();
    const uint64_t pc = a->st->pc;
    void* host = nullptr;
    uint64_t prot = 0;
    if (g_host.translate(a->vcpu, a->mm, pc & ~uint64_t(0xfff), VAN_ACCESS_EXEC, &host, &prot) == 0 &&
        (prot & VAN_PROT_EXEC))
        g_host.native->sample(a->vcpu, host, static_cast<uint32_t>((pc >> 2) & 1023), static_cast<uint32_t>(prot));
    if ((++v.native_samples & 255) == 0) {
        van_stats s{};
        van_cpu_get_stats(a->cpu, &s);
        g_host.native->vcpu_counters(a->vcpu, s.rgn_enters, v.native_samples, v.native_sample_ns);
    }
    v.native_sample_ns += plat::monotonic_ns() - t0;
}

void run_on_engine_stack(void* p)
{
    auto* a = static_cast<RunArgs*>(p);
    a->kind = a->step ? van_run_step(a->cpu, a->st, &a->ex) : van_run(a->cpu, a->st, a->budget, &a->ex);
    if (a->mm && (a->kind == VAN_EXIT_IRQ || a->kind == VAN_EXIT_BUDGET)) native_sample(a);
}

// The profile's log line and hot-set file (on a vCPU between its runs, or
// after the carriers ended): "<when>.<n>.hotset" in the profile directory,
// n the first number not taken. The counts are the engine's since it
// started, summed over the vCPUs: the calling vCPU's as they are, another
// vCPU's as of the end of its last run, or as they are once its carrier
// ended (ended: every carrier was joined); the blocks invalidated are the
// engine's own count
void profile_report(const char* when, bool ended)
{
    constexpr size_t kWords = sizeof(van_stats) / sizeof(uint64_t);
    uint64_t sum[kWords] = {};
    uint64_t x[16] = {};
    uint64_t engine_ns = 0, idle_ns = 0;
    std::string per_vcpu;
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        Vcpu& v = g_host.vcpus[i];
        if (!v.cpu) continue;
        uint64_t w[kWords];
        if (static_cast<int>(i) == t_vcpu || (ended && !v.alive.load(std::memory_order_acquire))) {
            van_stats s{};
            van_cpu_get_stats(v.cpu, &s);
            std::memcpy(w, &s, sizeof(w));
        } else {
            for (size_t k = 0; k < kWords; k++) w[k] = v.prof.counters[k].load(std::memory_order_relaxed);
        }
        for (size_t k = 0; k < kWords; k++) sum[k] += w[k];
        for (int k = 0; k < 16; k++) x[k] += v.prof.exits[k].load(std::memory_order_relaxed);
        const uint64_t ns = v.prof.engine_ns.load(std::memory_order_relaxed);
        engine_ns += ns;
        idle_ns += v.prof.idle_ns.load(std::memory_order_relaxed);
        char one[32];
        const int n = std::snprintf(one, sizeof(one), "%s%.3f", per_vcpu.empty() ? "" : "/", ns / 1e9);
        if (n > 0) per_vcpu.append(one, std::min<size_t>(static_cast<size_t>(n), sizeof(one) - 1));
    }
    van_stats s{};
    std::memcpy(&s, sum, sizeof(s));
    // each block once, not once for every vCPU that had its space selected
    s.blocks_invalidated = van_engine_blocks_invalidated(g_host.engine);
    uint64_t runs = 0, other = 0;
    for (int i = 0; i < 16; i++) runs += x[i];
    for (int i = 0; i < 16; i++)
        if (i != VAN_EXIT_SYSCALL && i != VAN_EXIT_PAGE_FAULT && i != VAN_EXIT_IRQ && i != VAN_EXIT_BUDGET)
            other += x[i];
    const auto u = [](uint64_t v) { return static_cast<unsigned long long>(v); };
    char line[1792];
    int len = std::snprintf(
        line, sizeof(line),
        "van-kernel: engine %s at %s: %.3f s since the start, %.3f s in the engine, %.3f s idle; "
        "%llu runs: %llu syscall, %llu page fault, %llu irq, %llu budget, %llu other; %llu guest instructions "
        "entered, %llu dispatches, %llu blocks translated (%llu instructions, %.3f s), %llu links patched, "
        "%llu indirect misses, %llu TLB fills, %llu TLB flushes, %llu slow accesses, %llu blocks invalidated, "
        "%llu cache evictions, %llu blocks cloned, %llu links prepatched, %llu resolve exits, %llu address "
        "space switches (%llu without a TLB bank), %llu indirect misses to cached blocks, %llu blocks found "
        "without the engine mutex; %u vCPUs, %s s in the engine\n",
        g_host.profile_dir.empty() ? "stats" : "profile", when, (plat::monotonic_ns() - g_host.profile_start) / 1e9,
        engine_ns / 1e9, idle_ns / 1e9,
        u(runs), u(x[VAN_EXIT_SYSCALL]), u(x[VAN_EXIT_PAGE_FAULT]), u(x[VAN_EXIT_IRQ]), u(x[VAN_EXIT_BUDGET]),
        u(other), u(s.insns_entered), u(s.dispatches), u(s.blocks_translated), u(s.insns_translated),
        s.translate_ns / 1e9, u(s.links_patched), u(s.indirect_misses), u(s.tlb_fills), u(s.tlb_flushes),
        u(s.slow_accesses), u(s.blocks_invalidated), u(s.cache_evictions), u(s.blocks_cloned), u(s.links_prepatched),
        u(s.resolve_exits), u(s.aspace_switches), u(s.tlb_bank_misses), u(s.indirect_cached),
        u(s.blocks_found_unlocked), g_host.ncpus.load(),
        per_vcpu.c_str());
    if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    if (g_host.units) {
        len = std::snprintf(line, sizeof(line),
                            "van-kernel: engine units at %s: %llu entries, %llu exits, %llu steps, %llu polls, "
                            "%llu indirect, %llu system calls, %llu resolves, %llu fills, %llu bindings, %llu frames "
                            "matched\n",
                            when, u(s.rgn_enters), u(s.rgn_exits), u(s.rgn_steps), u(s.rgn_polls), u(s.rgn_indirect),
                            u(s.rgn_syscalls), u(s.rgn_resolves), u(s.rgn_fills), u(s.rgn_bindings),
                            u(s.rgn_frames_matched));
        if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
    }
    if (g_host.profile_dir.empty()) return;

    std::vector<van::hotset::File> files;
    {
        std::lock_guard<std::mutex> lock(g_host.file_names_lock);
        for (const auto& [id, name] : g_host.file_names) files.push_back({id, name});
    }
    const std::string text = van::hotset::text(g_host.engine, files);
    for (int n = 1; n < 10000; n++) {
        const std::string path = g_host.profile_dir + "/" + when + "." + std::to_string(n) + ".hotset";
        const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd < 0 && errno == EEXIST) continue;
        if (fd < 0) {
            len = std::snprintf(line, sizeof(line), "van-kernel: engine profile: cannot create %s: %s\n",
                                path.c_str(), std::strerror(errno));
        } else {
            write_all(fd, text.data(), text.size());
            ::close(fd);
            len = std::snprintf(line, sizeof(line), "van-kernel: engine profile: wrote %s\n", path.c_str());
        }
        if (len > 0) log_text(line, std::min<uint64_t>(static_cast<uint64_t>(len), sizeof(line) - 1));
        break;
    }
}

// The end of a run, for the profile: its exit, its time and the engine's
// counters as they are now (this vCPU's thread)
void profile_run_end(Vcpu& v, uint32_t kind, uint64_t ns)
{
    add_to(v.prof.exits[kind & 15], 1);
    add_to(v.prof.engine_ns, ns);
    van_stats s{};
    van_cpu_get_stats(v.cpu, &s);
    uint64_t w[sizeof(van_stats) / sizeof(uint64_t)];
    std::memcpy(w, &s, sizeof(w));
    for (size_t k = 0; k < sizeof(w) / sizeof(w[0]); k++) v.prof.counters[k].store(w[k], std::memory_order_relaxed);
}

// The logged ranges the vCPUs dropped from their banks before runs
uint64_t tlb_catchups()
{
    uint64_t n = 0;
    for (unsigned i = 0; i < g_host.ncpus; i++) n += g_host.vcpus[i].tlb_catchups.load(std::memory_order_relaxed);
    return n;
}

// Enters the run state for a run of w (selected already): drops what the
// shootdowns of w since the bank's last run took away, and waits while one
// is in progress (engine_flush_tlb() has the ordering)
void run_enter(Vcpu& v, unsigned cpu, HostAspace* w)
{
    uint64_t& seen = synced_gen(v, w);
    for (;;) {
        if (seen != w->gen.load(std::memory_order_acquire)) tlb_catch_up(v, w, seen);
        v.run_state.fetch_or(kRunning, std::memory_order_seq_cst);
        const uint64_t flushing = w->flushing.load(std::memory_order_seq_cst);
        if (!flushing && w->gen.load(std::memory_order_seq_cst) == seen) return;
        v.run_state.fetch_and(~kRunning, std::memory_order_release);
        if (flushing)
            wait_for("a TLB shootdown", cpu, [w] { return w->flushing.load(std::memory_order_acquire) == 0; });
    }
}

uint64_t engine_run(uint64_t cpu, void* aspace, void* regs, uint64_t budget, uint64_t step, van_bridge_exit* out)
{
    if (!valid_cpu(cpu)) return VAN_BRIDGE_EXIT_IRQ;
    leave_if_stopping();
    if (parked_in_vain()) {
        // no run, as if an interrupt came first
        *out = van_bridge_exit{VAN_BRIDGE_EXIT_IRQ, 0, static_cast<van_cpu_state*>(regs)->pc, 0, 0, 0, 0, 0, 0};
        return VAN_BRIDGE_EXIT_IRQ;
    }
    Vcpu& v = g_host.vcpus[cpu];
    auto* w = static_cast<HostAspace*>(aspace);
    van_aspace* as = w ? w->as : nullptr;
    const bool profile = g_host.stats;
    // the profile's report at boot completion, outside the run state (a
    // shootdown need not wait for it)
    if (profile && g_host.profile_due.exchange(false, std::memory_order_acquire)) {
        static const char kBoot[] = "boot";
        van_call_on_stack(const_cast<char*>(kBoot),
                          [](void* w) { profile_report(static_cast<const char*>(w), false); }, v.engine_stack);
    }
    // the selection before the run state (engine_flush_tlb() reads them in
    // the other order)
    if (v.selected.load(std::memory_order_relaxed) != as) {
        v.selected.store(as, std::memory_order_relaxed);
        van_cpu_set_aspace(v.cpu, as);
    }
    if (w) run_enter(v, static_cast<unsigned>(cpu), w);
    else v.run_state.fetch_or(kRunning, std::memory_order_seq_cst);
    RunArgs a{v.cpu, static_cast<van_cpu_state*>(regs), budget, step != 0, 0, {}, static_cast<unsigned>(cpu),
              w && !step && g_host.native && g_host.native->sampling() ? w->mm : nullptr};
    v.run_pc.store(a.st->pc, std::memory_order_relaxed);
    v.in_guest.store(true, std::memory_order_release);
    // an interrupt raised before the run ends it at once
    if (pending_of(static_cast<unsigned>(cpu)).load(std::memory_order_acquire)) van_cpu_post(v.cpu, VAN_PENDING_IRQ);
    const uint64_t t0 = profile ? plat::monotonic_ns() : 0;
    van_call_on_stack(&a, run_on_engine_stack, v.engine_stack);
    const uint64_t ns = profile ? plat::monotonic_ns() - t0 : 0;
    v.in_guest.store(false, std::memory_order_release);
    v.run_state.fetch_and(~kRunning, std::memory_order_release);
    beat(v);
    // the pending word stays the record of what is pending; a stop posted
    // for this run is done with it
    van_cpu_clear(v.cpu, VAN_PENDING_IRQ | VAN_PENDING_STOP);
    add_to(v.runs, 1);
    if (profile) profile_run_end(v, a.kind, ns);
    *out = van_bridge_exit{a.kind, a.ex.flags, a.ex.pc,     a.ex.fault_addr, a.ex.esr,
                           a.ex.access, a.ex.fault, a.ex.insn, a.ex.imm};
    return a.kind;
}

// ---- the device runtime (on the calling vCPU's device-model stack) ----

template <typename F>
void on_device_stack(F&& fn)
{
    Vcpu* v = t_vcpu >= 0 ? &g_host.vcpus[t_vcpu] : nullptr;
    if (!v || !v->device_stack || v->on_device_stack) {
        fn();
        return;
    }
    v->on_device_stack = true;
    van_call_on_stack(&fn, [](void* p) { (*static_cast<F*>(p))(); }, v->device_stack);
    v->on_device_stack = false;
}

int64_t dev_init(const char* options, uint64_t page_size, char* error, uint64_t error_size)
{
    if (van_um_host_abi_version() != VAN_UM_HOST_ABI_VERSION) {
        set_error(error, error_size, "the runtime's device ABI does not match");
        return -plat::kEPROTO;
    }
    for (unsigned i = 0; i < g_host.ncpus; i++) {
        if (!g_host.vcpus[i].device_stack) g_host.vcpus[i].device_stack = plat::make_stack(kDeviceStack);
        if (!g_host.vcpus[i].device_stack) {
            set_error(error, error_size, "no stack for the device runtime");
            return -plat::kENOMEM;
        }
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

uint64_t dev_devmem_enter(uint64_t cpu)
{
    Runtime* rt = current();
    return rt ? rt->device_memory().enter_run(static_cast<unsigned>(cpu % DeviceMemory::kRunSlots)) : 0;
}

void dev_devmem_leave(uint64_t cpu)
{
    if (Runtime* rt = current()) rt->device_memory().leave_run(static_cast<unsigned>(cpu % DeviceMemory::kRunSlots));
}

// ---- vCPUs ----

void* carrier_main(void* p);

int64_t vcpu_start(uint64_t cpu, void (*entry)(uint64_t))
{
    if (cpu == 0 || !valid_cpu(cpu) || !entry) return -plat::kEINVAL;
    Vcpu& v = g_host.vcpus[cpu];
    bool expected = false;
    if (!v.started.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return -plat::kEBUSY;
    v.entry = entry;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kVcpuStack);
    // the carrier's signal mask is its own (carrier_main sets it)
    const int rc = pthread_create(&v.thread, &attr, carrier_main, reinterpret_cast<void*>(static_cast<uintptr_t>(cpu)));
    pthread_attr_destroy(&attr);
    if (rc != 0) {
        v.started.store(false, std::memory_order_release);
        return -plat::linux_errno(rc);
    }
    return 0;
}

void vcpu_kick(uint64_t cpu)
{
    if (valid_cpu(cpu)) wake_vcpu(static_cast<unsigned>(cpu));
}

// On vCPU cpu: its thread's scheduling class follows what it runs
void vcpu_hint(uint64_t cpu, uint64_t hint)
{
    if (!valid_cpu(cpu)) return;
    Vcpu& v = g_host.vcpus[cpu];
    v.hint.store(hint, std::memory_order_relaxed);
    if (!g_host.qos_map) return;
    const int qos = static_cast<int>(vcpu_qos_for_hint(hint));
    if (qos == v.qos) return;
    const uint64_t now = g_clock.now();
    if (v.qos >= 0)
        v.qos_ns[v.qos].fetch_add(now - v.qos_since.load(std::memory_order_relaxed), std::memory_order_relaxed);
    v.qos_since.store(now, std::memory_order_relaxed);
    v.qos = qos;
    v.qos_now.store(qos, std::memory_order_relaxed);
    plat::set_thread_qos(static_cast<VcpuQos>(qos));
    v.qos_changes.fetch_add(1, std::memory_order_relaxed);
}

uint64_t qos_changes()
{
    uint64_t n = 0;
    for (unsigned i = 0; i < g_host.ncpus; i++) n += g_host.vcpus[i].qos_changes.load(std::memory_order_relaxed);
    return n;
}

unsigned vcpus_started()
{
    unsigned n = 0;
    for (unsigned i = 0; i < g_host.ncpus; i++) n += g_host.vcpus[i].started.load(std::memory_order_relaxed);
    return n;
}

// The vCPUs' scheduling classes so far, summed over the vCPUs, for the log
// (any thread)
std::string qos_summary()
{
    char head[64];
    std::snprintf(head, sizeof(head), "%u of %u vCPUs started; ", vcpus_started(), g_host.ncpus.load());
    if (!g_host.qos_map) return std::string(head) + "vCPU QoS: fixed (vcpu_qos off)";
    uint64_t ns[kQosClasses] = {};
    const uint64_t now_ns = g_clock.now();
    for (unsigned c = 0; c < g_host.ncpus; c++) {
        const Vcpu& v = g_host.vcpus[c];
        for (int i = 0; i < kQosClasses; i++) ns[i] += v.qos_ns[i].load(std::memory_order_relaxed);
        const int now = v.qos_now.load(std::memory_order_relaxed);
        if (now >= 0) ns[now] += now_ns - v.qos_since.load(std::memory_order_relaxed);
    }
    char buf[256];
    std::snprintf(buf, sizeof(buf), "vCPU QoS: %llu changes; s in user-interactive %.1f, user-initiated %.1f, "
                  "default %.1f, utility %.1f, background %.1f",
                  static_cast<unsigned long long>(qos_changes()), ns[0] / 1e9, ns[1] / 1e9, ns[2] / 1e9,
                  ns[3] / 1e9, ns[4] / 1e9);
    return std::string(head) + buf;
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
        // the engine's profile, at the vCPU's next run
        if (g_host.stats) g_host.profile_due.store(true, std::memory_order_release);
        const std::string q = qos_summary();
        log_line("van-kernel: %s: %s; TLB shootdowns %llu (%llu runs stopped, %llu ranges dropped before a "
                 "run); suspended %llu times, the system slept %llu times, %llu ms in all\n",
                 when, q.c_str(), static_cast<unsigned long long>(g_host.shootdowns.load()),
                 static_cast<unsigned long long>(g_host.shootdown_stops.load()),
                 static_cast<unsigned long long>(tlb_catchups()),
                 static_cast<unsigned long long>(g_clock.suspensions()),
                 static_cast<unsigned long long>(g_clock.sleeps()),
                 static_cast<unsigned long long>(g_clock.suspended() / 1000000ull));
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

// return addresses of a fatal fault's frame chain in its report
constexpr int kFatalFrames = 16;

void set_fault_hook(van_bridge_fault_fn hook) { g_host.fault_hook.store(hook, std::memory_order_release); }

// Async-signal-safe text: a string, a number in hex or decimal
struct FaultLine {
    char buf[1024];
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
    void dec(uint64_t v)
    {
        char rev[21];
        int n = 0;
        do {
            rev[n++] = static_cast<char>('0' + v % 10);
            v /= 10;
        } while (v && n < 20);
        char d[21];
        for (int i = 0; i < n; i++) d[i] = rev[n - 1 - i];
        d[n] = 0;
        put(d);
    }
};

// The bridge's fatal(): the kernel cannot go on (a panic). On a vCPU's
// carrier outside an engine run (inside one the kernel's page provider
// runs in the middle of the engine's run) the run ends, not the process:
// the reason is kept for the run's error, a stop is asked for, which every
// other vCPU takes at its next stop point (the kernel's panic stopped them
// already: secondaries returned to their carriers, vCPU 0 idles), and this
// vCPU parks for good until every vCPU in the kernel is parked or gone
// (park(); a vCPU that never parks gives up the run within the stop's
// bound, as for a stop request), then leaves the kernel. No kernel code runs
// under a host lock, so the stop's lock is free here also when the kernel's
// fault hook (a signal handler) panics. Elsewhere the process ends.
[[noreturn]] void kernel_fatal(const char* reason, uint64_t len)
{
    const int cpu = vcpu_of_thread();
    Vcpu* v = cpu >= 0 ? &g_host.vcpus[cpu] : nullptr;
    if (!v || !v->can_leave || v->in_guest.load(std::memory_order_acquire)) fatal(reason, len);
    int none = 0;
    if (g_end.fatal_state.compare_exchange_strong(none, 1, std::memory_order_acq_rel)) {
        copy_line(g_end.reason, sizeof(g_end.reason), reason, len);
        g_end.fatal_state.store(2, std::memory_order_release);
    }
    FaultLine l;
    l.put("van-kernel: the kernel's fatal end on vCPU ");
    l.dec(static_cast<uint64_t>(cpu));
    l.put(": ");
    l.put(g_end.panic_state.load(std::memory_order_acquire) == 2 ? g_end.panic : "");
    l.put(g_end.panic_state.load(std::memory_order_acquire) == 2 ? "; " : "");
    l.put("the run ends\n");
    log_text(l.buf, l.len);
    {
        std::lock_guard<std::mutex> lock(g_stop.lock);
        if (!g_host.stop_requested.load(std::memory_order_relaxed)) {
            g_stop.requested_at = plat::monotonic_ns();
            g_host.stop_requested.store(true, std::memory_order_release);
        }
        if (!g_stop.ending)
            for (unsigned i = 0; i < g_host.ncpus; i++)
                if (static_cast<int>(i) != cpu) wake_vcpu(i);
    }
    g_stop.cv.notify_all();
    while (!park()) beat(*v);
    siglongjmp(v->leave, 1);
}

// The run's error after the kernel's fatal end ("" without one)
std::string kernel_end_error()
{
    if (g_end.fatal_state.load(std::memory_order_acquire) == 0) return "";
    if (g_end.panic_state.load(std::memory_order_acquire) == 2)
        return std::string("the kernel panicked: ") + g_end.panic;
    const char* reason = g_end.fatal_state.load(std::memory_order_acquire) == 2 ? g_end.reason : "";
    return std::string("the kernel's fatal end: ") + reason;
}

// A fault that kills the process: its signal, pc, fault address, the
// thread (a vCPU or another, with its system id and name), lr, sp and the
// frame chain's return addresses, the kernel's text, and the process's
// mappings (Linux), to kernel.log; once. A second thread's fatal fault
// waits for the first one's report (up to 2 s) before it ends the process.
void report_fatal_fault(int sig, const siginfo_t* si, const void* ctx)
{
    // 0: none, 1: being written, 2: written
    static std::atomic<int> state{0};
    int none = 0;
    if (!state.compare_exchange_strong(none, 1, std::memory_order_acq_rel)) {
        for (int i = 0; i < 200 && state.load(std::memory_order_acquire) != 2; i++) {
            timespec ts{0, 10000000};
            nanosleep(&ts, nullptr);
        }
        return;
    }
    van_bridge_fault f{};
    plat::fault_read(ctx, si, f);
    const int cpu = vcpu_of_thread();
    uint64_t tid = 0;
    char name[32] = {};
    plat::thread_identity(&tid, name, sizeof(name));
    FaultLine l;
    l.put(sig == SIGBUS ? "van-kernel: fatal SIGBUS" : "van-kernel: fatal SIGSEGV");
    l.put(" at pc ");
    l.hex(f.pc);
    l.put(", address ");
    l.hex(reinterpret_cast<uint64_t>(si->si_addr));
    l.put(", code ");
    l.hex(static_cast<uint64_t>(si->si_code));
    if (cpu >= 0) {
        l.put(", on vCPU ");
        l.hex(static_cast<uint64_t>(cpu));
        l.put(g_host.vcpus[cpu].in_guest.load(std::memory_order_relaxed) ? " (in an engine run)" : "");
    } else {
        l.put(", on a host thread");
    }
    l.put(" (thread ");
    l.dec(tid);
    l.put(" \"");
    l.put(name);
    l.put("\"); lr ");
    l.hex(f.x[30]);
    l.put(", sp ");
    l.hex(f.sp);
    l.put(", frames");
    uint64_t fp = f.x[29];
    for (int i = 0; i < kFatalFrames && fp && (fp & 7) == 0; i++) {
        uint64_t record[2];
        if (!plat::read_memory(fp, record, sizeof(record)) || !record[1]) break;
        l.put(" ");
        l.hex(record[1] & ((1ull << 48) - 1));
        if (record[0] == fp) break;
        fp = record[0];
    }
    l.put("; kernel text ");
    l.hex(g_host.fault_text.load(std::memory_order_acquire));
    l.put("+");
    l.hex(g_host.fault_text_size.load(std::memory_order_acquire));
    l.put("; mappings follow\n");
    write_all(2, l.buf, l.len);
    plat::write_maps(2);
    state.store(2, std::memory_order_release);
}

void on_fault(int sig, siginfo_t* si, void* ctx)
{
    const uint64_t pc = plat::fault_pc(ctx);
    const uint64_t text = g_host.fault_text.load(std::memory_order_acquire);
    const uint64_t text_size = g_host.fault_text_size.load(std::memory_order_acquire);
    const van_bridge_fault_fn hook = g_host.fault_hook.load(std::memory_order_acquire);
    const int cpu = vcpu_of_thread();
    if (hook && cpu >= 0 && pc >= text && pc - text < text_size) {
        van_bridge_fault f{};
        plat::fault_read(ctx, si, f);
        f.cpu = static_cast<uint64_t>(cpu);
        if (hook(&f) == 0) {
            plat::fault_write(ctx, f);
            return;
        }
    }
    // not a fault the kernel handles: reported, then the default action
    // (the fault again, at once, on return)
    report_fatal_fault(sig, si, ctx);
    signal(sig, SIG_DFL);
}

// The calling carrier's signal stack (each thread has its own: its vCPU's,
// made by the first run that needed it)
bool install_signal_stack(Vcpu& v, std::string* why)
{
    if (!v.signal_stack) v.signal_stack = plat::make_stack(kSignalStack);
    if (!v.signal_stack) return why && (*why = "no signal stack", false);
    stack_t ss{};
    ss.ss_size = kSignalStack;
    ss.ss_sp = v.signal_stack - kSignalStack;
    if (sigaltstack(&ss, nullptr) != 0) return why && (*why = "sigaltstack failed", false);
    return true;
}

bool install_fault_handler(std::string* why)
{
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
// Interrupts are polled (a vCPU takes its pending word when it enables
// them, in cpu_relax() and after an engine run or an idle wait): kernel
// code that loops without doing either, an engine run that misses its
// pending bit or a lost wake-up stops that vCPU for good. The watchdog
// thread looks at every running vCPU's pending word and beats every
// quarter of its threshold (at most every second); when an interrupt has
// stayed pending, or the vCPU has not beaten, for the threshold, it logs
// the stall and samples of the vCPU's registers and frame chain (a signal
// to its thread, whose handler copies them; the chain is read without
// faulting), again every minute while it lasts. Kernel locations are
// offsets in the image ("kernel+0x..."), host ones offsets in their
// module.

constexpr uint64_t kDefaultStallMs = 10000;
// ignored by default; only the vCPU threads leave it unblocked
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
    // the vCPU the next sample is of, and the last sample: its handler
    // stores the registers, then moves seq
    std::atomic<int> target{-1};
    std::atomic<uint64_t> seq{0};
    std::atomic<uint64_t> pc{0}, lr{0}, fp{0}, sp{0};
    std::atomic<bool> in_guest{false};
    // a carrier ends only outside a sample (it may be the target)
    std::mutex sampling;
};

Watchdog g_watch;

void on_sample(int, siginfo_t* si, void* ctx)
{
    const int cpu = vcpu_of_thread();
    if (cpu < 0 || cpu != g_watch.target.load(std::memory_order_acquire)) return;
    van_bridge_fault f{};
    plat::fault_read(ctx, si, f);
    g_watch.pc.store(f.pc, std::memory_order_relaxed);
    g_watch.lr.store(f.x[30], std::memory_order_relaxed);
    g_watch.fp.store(f.x[29], std::memory_order_relaxed);
    g_watch.sp.store(f.sp, std::memory_order_relaxed);
    g_watch.in_guest.store(g_host.vcpus[cpu].in_guest.load(std::memory_order_relaxed), std::memory_order_relaxed);
    g_watch.seq.fetch_add(1, std::memory_order_release);
}

struct Sample {
    uint64_t pc, lr, fp, sp;
    bool in_guest;
};

// Signals vCPU cpu and waits (bounded) for its handler's registers
bool sample_vcpu(unsigned cpu, Sample& out)
{
    std::lock_guard<std::mutex> guard(g_watch.sampling);
    const Vcpu& v = g_host.vcpus[cpu];
    if (!v.known.load(std::memory_order_acquire) || !v.alive.load(std::memory_order_acquire)) return false;
    g_watch.target.store(static_cast<int>(cpu), std::memory_order_release);
    const uint64_t seq = g_watch.seq.load(std::memory_order_acquire);
    if (pthread_kill(v.self.load(std::memory_order_relaxed), kSampleSignal) != 0) return false;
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

void report_stall(unsigned cpu, const char* what, uint64_t ms, bool first)
{
    log_line("van-kernel: stall: vCPU %u: %s for %llu ms\n", cpu, what, static_cast<unsigned long long>(ms));
    for (int i = 0; i < kSamplesPerReport; i++) {
        if (i) usleep(static_cast<useconds_t>(kSampleGapNs / 1000));
        Sample sm{};
        std::string text;
        if (!sample_vcpu(cpu, sm)) {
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
                              static_cast<unsigned long long>(
                                  g_host.vcpus[cpu].run_pc.load(std::memory_order_relaxed)));
            else
                std::snprintf(head, sizeof(head), "in the kernel");
            text = std::string(head) + ", pc " + where(pc) + ", lr " + where(lr) + ", frames" +
                   (chain.empty() ? std::string(" none") : chain);
            if (first && i == 0)
                g_host.stall_pc.store(kernel == ~0ull ? ~0ull : kernel - reinterpret_cast<uint64_t>(g_host.base),
                                      std::memory_order_relaxed);
        }
        log_line("van-kernel: stall: vCPU %u: sample %d: %s\n", cpu, i + 1, text.c_str());
    }
}

// What the watchdog tracks of one vCPU between looks
struct StallTrack {
    uint64_t last_raises = 0, last_beats = 0;
    uint64_t pending_since = 0, quiet_since = 0, reported_at = 0;
    bool stalled = false, watched = false;
};

void watchdog_loop()
{
    const uint64_t threshold = g_host.stall_ns;
    const auto interval = std::chrono::nanoseconds(
        std::min<uint64_t>(1000000000ull, std::max<uint64_t>(threshold / 4, 10000000ull)));
    // on the guest's clock: a suspension of the process is no stall
    StallTrack track[kMaxVcpus];
    int reports = 0;
    std::unique_lock<std::mutex> lock(g_watch.lock);
    while (!g_watch.stop) {
        g_watch.cv.wait_for(lock, interval);
        if (g_watch.stop) break;
        if (g_host.paused.load(std::memory_order_acquire)) {
            // paused: no vCPU runs, and the guest's clock stands still
            g_watch.cv.wait(lock, [] { return g_watch.stop || !g_host.paused.load(std::memory_order_acquire); });
            continue;
        }
        const uint64_t now = g_clock.now();
        for (unsigned cpu = 0; cpu < g_host.ncpus; cpu++) {
            Vcpu& v = g_host.vcpus[cpu];
            StallTrack& t = track[cpu];
            if (!g_host.entered.load(std::memory_order_acquire) || !v.alive.load(std::memory_order_acquire)) {
                t.watched = false;
                continue;
            }
            const uint64_t pending = pending_of(cpu).load(std::memory_order_acquire);
            const uint64_t raises = v.raises.load(std::memory_order_relaxed);
            const uint64_t beats = v.beats.load(std::memory_order_relaxed);
            if (!t.watched) {
                // the vCPU started since the last look
                t = StallTrack{raises, beats, 0, now, 0, false, true};
                continue;
            }
            // nonzero since the last look without becoming zero (no new
            // raise from zero): the same interrupts are still pending
            if (!pending) t.pending_since = 0;
            else if (raises != t.last_raises || !t.pending_since) t.pending_since = now;
            t.last_raises = raises;
            if (beats != t.last_beats) t.quiet_since = now;
            t.last_beats = beats;

            const bool not_taken = t.pending_since && now - t.pending_since >= threshold;
            const bool quiet = now - t.quiet_since >= threshold;
            if (!not_taken && !quiet) {
                t.stalled = false;
                continue;
            }
            const bool first = !t.stalled;
            if ((first || now - t.reported_at >= kStallRepeatNs) && reports < kStallReportsMax) {
                if (first) g_host.stalls.fetch_add(1, std::memory_order_relaxed);
                char what[160];
                if (not_taken)
                    std::snprintf(what, sizeof(what), "interrupts 0x%llx pending, not taken",
                                  static_cast<unsigned long long>(pending));
                else
                    std::snprintf(what, sizeof(what), "no clock, timer, idle wait or engine-run end on the vCPU");
                const uint64_t ms = (now - (not_taken ? t.pending_since : t.quiet_since)) / 1000000ull;
                lock.unlock();
                report_stall(cpu, what, ms, first);
                lock.lock();
                t.reported_at = now;
                reports++;
            }
            t.stalled = true;
        }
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
    if (o.vcpus > kMaxVcpus)
        return why && (*why = "at most " + std::to_string(kMaxVcpus) + " vCPUs", false);
    g_host.ncpus = o.vcpus ? static_cast<unsigned>(o.vcpus) : 1;
    const uint64_t previous_page = g_host.host_page;
    g_host.cmdline = o.cmdline ? o.cmdline : "";
    g_host.log = o.log;
    g_host.log_opaque = o.log_opaque;
    g_host.native = static_cast<van::runtime::native::Hooks*>(o.native);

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
    const std::string mem = van::runtime::cmdline_value(g_host.cmdline, "mem=");
    uint64_t ram = mem.empty() ? (64ull << 20) : parse_size(mem);
    ram = (ram + page - 1) & ~(page - 1);
    if (ram <= image.image_end) return why && (*why = "mem= leaves no RAM after the image", false);
    const std::string initrd = van::runtime::cmdline_value(g_host.cmdline, "initrd=");
    if (!initrd.empty() && !read_file(initrd, g_host.initrd, why)) return false;

    const uint64_t vmalloc = o.vmalloc_size ? (o.vmalloc_size + page - 1) & ~(page - 1) : kDefaultVmalloc;
    g_host.stall_ns = o.stall_ms == UINT64_MAX ? 0
                      : o.stall_ms         ? std::min<uint64_t>(o.stall_ms, 1ull << 40) * 1000000ull
                                           : kDefaultStallMs * 1000000ull;
    // the option file's settings of the host (the runtime reads it again,
    // and reports what is wrong with it)
    van::runtime::Config cfg;
    const std::string options = van::runtime::cmdline_value(g_host.cmdline, "vanrt=");
    if (options.empty() || !van::runtime::load_config(options, cfg, nullptr)) cfg = van::runtime::Config{};
    g_host.qos_map = cfg.vcpu_qos;
    g_host.profile_dir = cfg.engine_profile;
    g_host.stats = cfg.engine_stats || !cfg.engine_profile.empty();
    g_host.units_path = cfg.engine_units;
    g_host.units_map = cfg.engine_units_map;
    g_host.profile_start = plat::monotonic_ns();
    const uint64_t files = options.empty() ? 0 : files_size(cfg, page);

    // An earlier run's window: the same one for the same image, host page
    // and placement where its reservation holds this layout (RAM, files
    // area and virtual area from the same base; smaller RAM, as the
    // in-process guest's under a memory limit may be, keeps it), else a
    // new one (the old stays reserved); its RAM went at the end of that
    // run (here only after a load that failed)
    const uint64_t window_size = ram + files + vmalloc;
    const bool reuse = g_host.base && g_host.image_path == o.image && previous_page == page &&
                       g_host.text_end == image.text_end && g_host.mem_start == image.mem_start &&
                       g_host.layout_low == (o.low_window != 0) && window_size <= g_host.reserved_size;
    if (g_host.base && g_host.ram_live) release_window();
    g_host.host_page = page;
    g_host.image_path = o.image;
    g_host.text_end = image.text_end;
    g_host.entry = image.entry;
    g_host.mem_start = image.mem_start;
    g_host.ram_end = ram;
    g_host.layout_low = o.low_window != 0;
    g_host.files_end = ram + files;
    g_host.files_next = ram;
    g_host.window_size = window_size;
    if (!reuse) {
        g_host.reserved_size = 0;
        g_host.base = plat::place_window(g_host.window_size, page, g_host.layout_low, why);
        if (!g_host.base) return why && (*why = "cannot reserve the window: " + *why, false);
        g_host.reserved_size = window_size;
        const uint64_t base = reinterpret_cast<uint64_t>(g_host.base);
        log_line("van-kernel: window at 0x%llx, %llu MiB; the kernel's user address space ends at 0x%llx\n",
                 static_cast<unsigned long long>(base), static_cast<unsigned long long>(g_host.window_size >> 20),
                 static_cast<unsigned long long>(plat::user_top(base)));
    }
    van::runtime::set_kernel_services(&g_services);

    // the text, read-only and executable, in place; RAM from the first
    // writable page, one memory object, new for each run
    if (!plat::map_text(g_host.image, g_host.base, image.text_end, why)) return false;
    g_host.fault_text.store(reinterpret_cast<uint64_t>(g_host.base), std::memory_order_release);
    g_host.fault_text_size.store(image.text_end, std::memory_order_release);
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
    b.pending = reinterpret_cast<uint64_t*>(g_pending);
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
    b.engine_flush_cpu_tlb = engine_flush_cpu_tlb;
    b.engine_run = engine_run;
    b.engine_files = g_host.profile_dir.empty() ? 0 : 1;
    b.engine_map_file = engine_map_file;
    b.engine_unmap_file = engine_unmap_file;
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
    b.ncpus = g_host.ncpus;
    b.vcpu_start = vcpu_start;
    b.vcpu_kick = vcpu_kick;
    b.vcpu_hint = vcpu_hint;
    b.set_fault_hook = set_fault_hook;
    b.fatal = kernel_fatal;
    return true;
}

// ---- the carriers ----

struct EntryArgs {
    van_kernel_entry_fn entry;
    int64_t result;
    std::string error;
};

EntryArgs g_entry;

// A vCPU's carrier thread: vCPU 0 runs the kernel's entry (and first sets
// up what the process's signals need), the others the entry vcpu_start()
// named
void carrier_end(Vcpu& v, unsigned cpu)
{
    v.can_leave = false;
    // no longer one of the vCPUs a stop waits for
    {
        std::lock_guard<std::mutex> lock(g_stop.lock);
        v.done.store(true, std::memory_order_release);
        if (cpu == 0) g_stop.v0_done = true;
        // the vCPUs still in the kernel may all be parked for a pause now
        hold_if_all_parked();
    }
    g_stop.cv.notify_all();
    // the watchdog no longer samples this thread
    std::lock_guard<std::mutex> guard(g_watch.sampling);
    v.alive.store(false, std::memory_order_release);
}

void* carrier_main(void* p)
{
    const unsigned cpu = static_cast<unsigned>(reinterpret_cast<uintptr_t>(p));
    Vcpu& v = g_host.vcpus[cpu];
    // who the vCPU is, before any fault can reach the handler
    t_vcpu = static_cast<int>(cpu);
    v.self.store(pthread_self(), std::memory_order_relaxed);
    v.known.store(true, std::memory_order_release);
    // only the synchronous fault signals reach the vCPU
    sigset_t set;
    sigfillset(&set);
    for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP}) sigdelset(&set, s);
    // and the watchdog's samples
    if (g_host.stall_ns) sigdelset(&set, kSampleSignal);
    pthread_sigmask(SIG_SETMASK, &set, nullptr);
    bool ready = true;
    if (cpu == 0) {
        ready = install_signal_stack(v, &g_entry.error) && install_fault_handler(&g_entry.error) &&
                watchdog_start(&g_entry.error);
        if (!ready) g_entry.result = -1;
    } else {
        std::string why;
        ready = install_signal_stack(v, &why);
        if (!ready) log_line("van-kernel: vCPU %u: %s\n", cpu, why.c_str());
    }
    if (ready) {
        v.alive.store(true, std::memory_order_release);
        if (cpu == 0) g_host.entered.store(true, std::memory_order_release);
        // a stop request's jump back lands here (leave_if_stopping())
        if (sigsetjmp(v.leave, 0) == 0) {
            v.can_leave = true;
            if (cpu == 0) g_entry.result = g_entry.entry(&g_host.bridge);
            else v.entry(cpu);
        } else if (cpu == 0) {
            g_entry.result = VAN_KERNEL_HOST_STOPPED;
        }
    }
    carrier_end(v, cpu);
    return nullptr;
}

// vCPU 0's carrier ended, or kStopGiveUpNs passed since a stop request:
// whether it ended (on the run's thread)
bool wait_for_vcpu0()
{
    std::unique_lock<std::mutex> lk(g_stop.lock);
    for (;;) {
        if (g_stop.v0_done) return true;
        if (!g_host.stop_requested.load(std::memory_order_acquire)) {
            g_stop.cv.wait(lk);
            continue;
        }
        const uint64_t now = plat::monotonic_ns(), end = g_stop.requested_at + kStopGiveUpNs;
        if (now >= end) return false;
        g_stop.cv.wait_for(lk, std::chrono::nanoseconds(end - now));
    }
}

// Joins the carriers of vCPUs 1.. once their entries returned (the kernel
// returns from its entry after them) or they left the kernel; one that has
// not is reported and left kJoinWaitNs after the join began or, once a
// stop was requested, kStopGiveUpNs after the request (the bound of the
// whole stop). Whether every one was joined.
constexpr uint64_t kJoinWaitNs = 10'000'000'000ull;

bool join_secondaries()
{
    bool all = true;
    const uint64_t began = plat::monotonic_ns();
    const auto deadline = [began] {
        std::lock_guard<std::mutex> lock(g_stop.lock);
        return g_host.stop_requested.load(std::memory_order_acquire) ? g_stop.requested_at + kStopGiveUpNs
                                                                      : began + kJoinWaitNs;
    };
    for (unsigned i = 1; i < g_host.ncpus; i++) {
        Vcpu& v = g_host.vcpus[i];
        if (!v.started.load(std::memory_order_acquire)) continue;
        while (!v.known.load(std::memory_order_acquire) || v.alive.load(std::memory_order_acquire)) {
            if (plat::monotonic_ns() >= deadline()) break;
            usleep(1000);
        }
        if (v.alive.load(std::memory_order_acquire) || !v.known.load(std::memory_order_acquire)) {
            log_line("van-kernel: vCPU %u did not return from its entry\n", i);
            all = false;
            continue;
        }
        pthread_join(v.thread, nullptr);
    }
    return all;
}

// What a run starts from (the fields an earlier run of the process left)
void reset_run()
{
    for (Vcpu& v : g_host.vcpus) {
        v.thread = pthread_t{};
        v.known.store(false, std::memory_order_release);
        v.started.store(false, std::memory_order_release);
        v.alive.store(false, std::memory_order_release);
        v.done.store(false, std::memory_order_release);
        v.entry = nullptr;
        v.can_leave = false;
        v.selected.store(nullptr, std::memory_order_relaxed);
        v.run_state.store(0, std::memory_order_relaxed);
        v.in_guest.store(false, std::memory_order_relaxed);
        for (Vcpu::Synced& s : v.synced) s = {};
        v.synced_clock = 0;
        v.tlb_catchups.store(0);
        v.runs.store(0);
        v.on_device_stack = false;
        v.timer_deadline = v.timer_period = 0;
        v.raises.store(0);
        v.beats.store(0);
        v.run_pc.store(0);
        v.hint.store(~0ull);
        v.qos_changes.store(0);
        v.qos = -1;
        for (auto& ns : v.qos_ns) ns.store(0);
        v.qos_since.store(0);
        v.qos_now.store(-1);
        for (auto& x : v.prof.exits) x.store(0);
        v.prof.engine_ns.store(0);
        v.prof.idle_ns.store(0);
        for (auto& x : v.prof.counters) x.store(0);
    }
    for (auto& w : g_pending) w.store(0, std::memory_order_release);
    g_host.entered.store(false);
    g_host.fault_hook.store(nullptr, std::memory_order_release);
    g_host.shootdowns.store(0);
    g_host.shootdown_stops.store(0);
    g_host.maps.store(0);
    g_host.unmaps.store(0);
    g_host.protects.store(0);
    g_host.discards.store(0);
    g_host.refused.store(0);
    g_host.stalls.store(0);
    g_host.stall_pc.store(~0ull);
    g_host.profile_due.store(false);
    g_entry.result = 0;
    g_entry.error.clear();
    g_end.panic_state.store(0, std::memory_order_release);
    g_end.fatal_state.store(0, std::memory_order_release);
    g_end.panic[0] = g_end.reason[0] = 0;
    std::lock_guard<std::mutex> lock(g_stop.lock);
    g_stop.parked = 0;
    g_stop.leave = false;
    g_stop.v0_done = false;
    g_stop.ending = false;
    g_pause = Pause{};
    g_host.pause_requested.store(false, std::memory_order_release);
    g_host.paused.store(false, std::memory_order_release);
    std::lock_guard<std::mutex> timer(g_host.timer_lock);
    g_host.timer_held = false;
}

// The calling thread's synchronous fault signals unblocked while it runs
// the kernel, as a host thread's (host_thread_signal_mask()), and its own
// mask back when the run returns: a fault of its host work (load(), the
// device runtime's end, the window's release) is reported also where the
// caller started the thread with them blocked (the in-process guest's boot
// thread has them unblocked from its start: van_vm_start())
class CallerFaultsUnblocked {
public:
    CallerFaultsUnblocked()
    {
        sigset_t faults;
        sigemptyset(&faults);
        for (int s : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP}) sigaddset(&faults, s);
        pthread_sigmask(SIG_UNBLOCK, &faults, &old_);
    }
    ~CallerFaultsUnblocked() { pthread_sigmask(SIG_SETMASK, &old_, nullptr); }
    CallerFaultsUnblocked(const CallerFaultsUnblocked&) = delete;
    CallerFaultsUnblocked& operator=(const CallerFaultsUnblocked&) = delete;

private:
    sigset_t old_;
};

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
    {
        std::lock_guard<std::mutex> lock(g_stop.lock);
        if (g_host.running.load(std::memory_order_acquire)) {
            set_error(error, error_size, "a kernel runs in this process");
            return -1;
        }
        g_host.running.store(true, std::memory_order_release);
        g_host.stop_requested.store(false, std::memory_order_release);
    }
    reset_run();
    // this host's fault handler reports a fault of every other thread, so
    // the device runtime's and the renderer's threads leave the fault
    // signals unblocked (blocked, they would end the process unreported),
    // and so does the calling thread until the run returns
    van::runtime::set_host_thread_faults(true);
    const CallerFaultsUnblocked caller_faults;
    if (!load(*options, &why) || !platform::timer_start(timer_expired, &why)) {
        set_error(error, error_size, why.c_str());
        std::lock_guard<std::mutex> lock(g_stop.lock);
        g_host.running.store(false, std::memory_order_release);
        return -1;
    }
    heartbeat_start();

    // the entry point, at its link address in the window
    g_entry.entry =
        reinterpret_cast<van_kernel_entry_fn>(reinterpret_cast<uint64_t>(g_host.base) + g_host.entry);
    g_entry.result = 0;
    Vcpu& v0 = g_host.vcpus[0];
    v0.started.store(true, std::memory_order_release);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, kVcpuStack);
    int64_t result = -1;
    // every carrier ended (the run can be cleaned up)
    bool ended = true;
    if (pthread_create(&v0.thread, &attr, carrier_main, nullptr) == 0) {
        ended = wait_for_vcpu0();
        if (ended) pthread_join(v0.thread, nullptr);
        else log_line("van-kernel: vCPU 0 did not leave the kernel on the stop request\n");
        // while every carrier lives: the watchdog signals them
        watchdog_stop();
        ended = join_secondaries() && ended;
        result = g_entry.result;
        // the kernel's fatal end: the run failed with its reason
        const std::string end = kernel_end_error();
        if (!end.empty()) result = -1;
        if (!ended)
            set_error(error, error_size,
                      (end.empty() ? std::string() : end + "; ")
                          .append("a vCPU did not leave the kernel on the stop request")
                          .c_str());
        else if (!end.empty()) set_error(error, error_size, end.c_str());
        else if (result < 0 && !g_entry.error.empty()) set_error(error, error_size, g_entry.error.c_str());
        else if (result < 0) set_error(error, error_size, "the kernel refused the bridge table");
        if (!ended) result = -1;
    } else {
        set_error(error, error_size, "cannot start the vCPU thread");
    }
    pthread_attr_destroy(&attr);
    // a run that ended while paused (a stop): the pause's time is the
    // guest clock's suspended time as at a resume; after this no pause
    // holds (no vCPU is in the kernel) and a resume has nothing to do
    {
        std::lock_guard<std::mutex> calls(g_pause_calls);
        if (g_clock.paused()) {
            const uint64_t ns = g_clock.unpause();
            log_line("van-kernel: the run ended while paused, %llu ms after the pause\n",
                     static_cast<unsigned long long>(ns / 1000000ull));
        }
        g_host.paused.store(false, std::memory_order_release);
        std::lock_guard<std::mutex> lock(g_host.timer_lock);
        g_host.timer_held = false;
    }
    platform::timer_stop();
    heartbeat_stop();
    if (!ended) {
        // a carrier may still run kernel code: the window, the engine and
        // the device runtime stay, and no later run starts in the process
        log_line("van-kernel: a vCPU still runs; the kernel cannot run again in this process\n");
        return result;
    }
    {
        std::lock_guard<std::mutex> lock(g_stop.lock);
        g_stop.ending = true;
    }
    if (g_host.stats && g_host.engine) profile_report("exit", true);
    // the native-code pipeline reads no frame and registers no unit from
    // here on (the files area goes with the device runtime, RAM after it)
    if (g_host.native) g_host.native->run_ending();
    // the device runtime, which the kernel stops when it halts or reboots:
    // stopped and gone, so a later run makes its own; then the engine
    van::runtime::destroy_current();
    engine_end_run();
    // the kernel and the devices are gone: its RAM given back now, not at
    // a later run's load (a stopped guest would keep it)
    if (g_host.base && g_host.ram_live) {
        const uint64_t t0 = plat::monotonic_ns();
        release_window();
        log_line("van-kernel: the window's RAM given back in %llu ms\n",
                 static_cast<unsigned long long>((plat::monotonic_ns() - t0) / 1000000ull));
    }

    log_line("van-kernel: window calls: %llu map, %llu unmap, %llu protect, %llu discard; %llu refused\n",
             static_cast<unsigned long long>(g_host.maps.load()), static_cast<unsigned long long>(g_host.unmaps.load()),
             static_cast<unsigned long long>(g_host.protects.load()),
             static_cast<unsigned long long>(g_host.discards.load()),
             static_cast<unsigned long long>(g_host.refused.load()));
    log_line("van-kernel: vCPUs: %u of %u started; TLB shootdowns %llu, %llu runs stopped, %llu ranges dropped "
             "before a run\n",
             vcpus_started(), g_host.ncpus.load(), static_cast<unsigned long long>(g_host.shootdowns.load()),
             static_cast<unsigned long long>(g_host.shootdown_stops.load()),
             static_cast<unsigned long long>(tlb_catchups()));
    if (g_clock.suspensions() || g_clock.sleeps() || g_clock.pauses())
        log_line("van-kernel: the host was suspended %llu times, its system slept %llu times and the guest was "
                 "paused %llu times, %llu ms in all\n",
                 static_cast<unsigned long long>(g_clock.suspensions()),
                 static_cast<unsigned long long>(g_clock.sleeps()),
                 static_cast<unsigned long long>(g_clock.pauses()),
                 static_cast<unsigned long long>(g_clock.suspended() / 1000000ull));
    if (result == VAN_KERNEL_HOST_STOPPED) log_line("van-kernel: the kernel left on a stop request\n");
    if (g_end.fatal_state.load(std::memory_order_acquire))
        log_line("van-kernel: the run ended on the kernel's fatal end; the kernel may run again in this process\n");
    std::lock_guard<std::mutex> lock(g_stop.lock);
    g_host.stop_requested.store(false, std::memory_order_release);
    g_host.running.store(false, std::memory_order_release);
    return result;
}

extern "C" uint64_t van_kernel_host_default_vcpus(void) { return plat::default_vcpus(plat::host_cores()); }

extern "C" int van_kernel_host_request_stop(void)
{
    {
        std::lock_guard<std::mutex> lock(g_stop.lock);
        if (!g_host.running.load(std::memory_order_acquire)) return -1;
        if (!g_host.stop_requested.load(std::memory_order_relaxed)) {
            g_stop.requested_at = plat::monotonic_ns();
            g_host.stop_requested.store(true, std::memory_order_release);
        }
        // out of idle waits and engine runs, to their stop points (under
        // the lock: the run's end destroys the engine's vCPUs only after it
        // took the lock once the carriers ended)
        if (!g_stop.ending)
            for (unsigned i = 0; i < g_host.ncpus; i++) wake_vcpu(i);
    }
    g_stop.cv.notify_all();
    return 0;
}

extern "C" int van_kernel_host_running(void) { return g_host.running.load(std::memory_order_acquire) ? 1 : 0; }

// A pause's refusal as its reason (van_kernel_host_pause())
static const char* pause_refusal(int rc)
{
    switch (rc) {
    case VAN_KERNEL_HOST_PAUSE_E_NO_RUN: return "no kernel runs";
    case VAN_KERNEL_HOST_PAUSE_E_STARTING: return "the kernel has not started";
    case VAN_KERNEL_HOST_PAUSE_E_STOPPING: return "the kernel is stopping";
    case VAN_KERNEL_HOST_PAUSE_E_ENDING: return "the run ends by itself";
    default: return "not every vCPU parked";
    }
}

extern "C" int van_kernel_host_pause(uint64_t timeout_ms, char* error, size_t error_size)
{
    std::lock_guard<std::mutex> calls(g_pause_calls);
    unsigned vcpus = 0;
    uint64_t parked_ms = 0;
    {
        std::unique_lock<std::mutex> lk(g_stop.lock);
        int refused = 0;
        if (!g_host.running.load(std::memory_order_acquire)) refused = VAN_KERNEL_HOST_PAUSE_E_NO_RUN;
        else if (g_host.stop_requested.load(std::memory_order_acquire)) refused = VAN_KERNEL_HOST_PAUSE_E_STOPPING;
        else if (g_stop.ending) refused = VAN_KERNEL_HOST_PAUSE_E_ENDING;
        else if (!g_host.entered.load(std::memory_order_acquire)) refused = VAN_KERNEL_HOST_PAUSE_E_STARTING;
        else if (!vcpus_in_kernel()) refused = VAN_KERNEL_HOST_PAUSE_E_ENDING;
        if (refused) {
            set_error(error, error_size, pause_refusal(refused));
            return refused;
        }
        if (g_host.paused.load(std::memory_order_acquire)) return 0;
        // a new request; the vCPUs still parked from the last one (right
        // after its resume) count for it
        g_pause.held = false;
        g_pause.parked_most = g_pause.parked;
        g_pause.asked_at = plat::monotonic_ns();
        g_pause.held_at = 0;
        g_host.pause_requested.store(true, std::memory_order_release);
        hold_if_all_parked();
        // out of idle waits and engine runs, to their stop points
        for (unsigned i = 0; i < g_host.ncpus; i++) wake_vcpu(i);
        g_stop.cv.notify_all();
        const uint64_t deadline = g_pause.asked_at + timeout_ms * 1000000ull;
        for (;;) {
            if (g_pause.held || g_host.stop_requested.load(std::memory_order_acquire) || !vcpus_in_kernel()) break;
            const uint64_t now = plat::monotonic_ns();
            if (now >= deadline) break;
            g_stop.cv.wait_for(lk, std::chrono::nanoseconds(std::min<uint64_t>(deadline - now, kParkWaitNs)));
        }
        vcpus = vcpus_in_kernel();
        if (!g_pause.held) {
            // the request taken back: the guest runs on
            char why[160];
            int rc = VAN_KERNEL_HOST_PAUSE_E_TIMEOUT;
            if (g_host.stop_requested.load(std::memory_order_acquire)) rc = VAN_KERNEL_HOST_PAUSE_E_STOPPING;
            else if (!vcpus) rc = VAN_KERNEL_HOST_PAUSE_E_ENDING;
            if (rc != VAN_KERNEL_HOST_PAUSE_E_TIMEOUT)
                std::snprintf(why, sizeof(why), "%s", pause_refusal(rc));
            else
                std::snprintf(why, sizeof(why), "%u of %u vCPUs parked at once within %llu ms", g_pause.parked_most,
                              vcpus, static_cast<unsigned long long>(timeout_ms));
            g_host.pause_requested.store(false, std::memory_order_release);
            g_stop.cv.notify_all();
            lk.unlock();
            set_error(error, error_size, why);
            log_line("van-kernel: no pause: %s; the kernel runs on\n", why);
            return rc;
        }
        parked_ms = (g_pause.held_at - g_pause.asked_at) / 1000000ull;
    }
    // no kernel code runs: the guest's clock, the timer, the heartbeat and
    // the watchdog stand still too
    g_clock.pause();
    {
        std::lock_guard<std::mutex> lock(g_host.timer_lock);
        g_host.timer_held = true;
        timer_rearm_locked();
    }
    heartbeat_hold(true);
    g_host.paused.store(true, std::memory_order_release);
    log_line("van-kernel: paused: %u vCPUs parked in %llu ms\n", vcpus, static_cast<unsigned long long>(parked_ms));
    return 0;
}

extern "C" int van_kernel_host_resume(void)
{
    std::lock_guard<std::mutex> calls(g_pause_calls);
    if (!g_host.paused.load(std::memory_order_acquire)) return 0;
    // the clock first: the vCPUs' first reads are on after the pause
    const uint64_t ns = g_clock.unpause();
    g_host.paused.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(g_host.timer_lock);
        g_host.timer_held = false;
        timer_rearm_locked();
    }
    heartbeat_hold(false);
    {
        std::lock_guard<std::mutex> lock(g_watch.lock);
    }
    g_watch.cv.notify_all();
    log_line("van-kernel: resumed after %llu ms paused (%llu ms suspended in all)\n",
             static_cast<unsigned long long>(ns / 1000000ull),
             static_cast<unsigned long long>(g_clock.suspended() / 1000000ull));
    {
        std::lock_guard<std::mutex> lock(g_stop.lock);
        // the kernel adds the pause to its boot and real-time clocks
        if (!g_stop.ending) raise(0, VAN_BRIDGE_PENDING_RESUMED);
        g_pause.held = false;
        g_host.pause_requested.store(false, std::memory_order_release);
    }
    g_stop.cv.notify_all();
    return 0;
}

extern "C" int van_kernel_host_paused(void) { return g_host.paused.load(std::memory_order_acquire) ? 1 : 0; }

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
    out->vcpu_hint = g_host.vcpus[0].hint.load();
    out->qos_changes = qos_changes();
    out->vcpus = g_host.ncpus;
    out->vcpus_started = vcpus_started();
    out->shootdowns = g_host.shootdowns.load();
    out->shootdown_stops = g_host.shootdown_stops.load();
    out->pauses = g_clock.pauses();
    out->paused_ns = g_clock.paused_ns();
    uint64_t runs = 0;
    for (unsigned i = 0; i < g_host.ncpus; i++) runs += g_host.vcpus[i].runs.load(std::memory_order_relaxed);
    out->engine_runs = runs;
    out->pause_parked = g_host.pause_parked.load(std::memory_order_relaxed);
    return 0;
}
