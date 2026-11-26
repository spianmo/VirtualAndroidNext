// SPDX-License-Identifier: GPL-2.0-or-later
//
// runtime-kernel-host, runtime-kernel-host-16k: the freestanding kernel's
// host (van_kernel_host_run()) with a stand-in image in the kernel's format
// (tests/kernel_host/): loading and relocation, aliasing RAM into the
// virtual area, the host-page rules (with a host page of 16 KiB every
// mapping that is not in whole 16 KiB pages is refused, as on an Apple
// host), the timer and the idle wait, a fault of the image's code passed
// to its hook, and the host's count of window calls and refusals; the
// stall watchdog (threshold 1 s) reports nothing.
//
// runtime-kernel-host-stall ("stall"): the image spins 1.5 s without
// taking the timer's pending bit; the watchdog reports one stall whose
// first sample's innermost kernel frame is in the image's spin(). Before
// that, in child processes, a host thread faults while the image spins:
// one the test starts, and one a thread of the device runtime's
// (van::runtime::start_host_thread(), whose mask a renderer's threads
// inherit) starts, as a renderer starts its own; in a third the thread
// that called van_kernel_host_run(), started with every signal blocked
// (by a caller that did not set set_host_thread_faults(true)), faults in
// the host's log of the run's end, after the device
// runtime's end and the window's release; each process dies of SIGSEGV,
// and the host's report of the fault (its pc, address and thread, by
// name for the second and the third) is on standard error first. A
// sanitizer's report in a child (a ThreadSanitizer data race of the
// fault handler) fails the test, with the child's standard error shown.
//
// runtime-kernel-host-smp ("smp"): the image's smp mode on 4 vCPUs (other
// vCPUs started, kernel bits and kicks, a timer each, TLB shootdowns while
// vCPU 1 runs guest code on the engine) three times in the process; after
// the first run the process's mapped memory (Linux: VmSize; Darwin: the
// accessible regions and the host's reservations, by their tag, but not
// the allocator's regions) grows by less than 1 MiB over the other two,
// and on Darwin the allocator's bytes in use by less than 1 MiB (the host
// keeps each vCPU's stacks for later runs; not checked in a
// ThreadSanitizer build, whose runtime maps state of its own for every new
// thread).
//
// runtime-kernel-host-release ("release"): the image writes half of its
// RAM; once the run returned, the process's resident memory (Linux: VmRSS;
// Darwin: the physical footprint) is back to within a quarter of that of
// what it was before the run (the host gave RAM back). Six runs in the
// process, of 64, 64, 48, 64, 96 and 64 MiB of RAM: the host reserves a
// window for the first and the fifth only (its log's "van-kernel: window
// at" lines), as a window whose reservation holds a later run's layout is
// reused for it, also when that run has more RAM than the one before.
//
// runtime-kernel-host-stop ("stop"): runs of the image's stop mode on 4
// and then 2 vCPUs, each ended by van_kernel_host_request_stop() once its
// vCPUs started: one vCPU holds a lock across its stop points while
// another spins for it and then for a third one's answer without any
// bridge call (what a naive leave at the first stop point would leave
// spinning forever); each run must end with VAN_KERNEL_HOST_STOPPED within
// 5 s of the request and give its RAM back (it wrote 128 MiB; the resident
// memory grows by at most a quarter of that), while another thread reads
// the host's statistics throughout, and a run of the smp mode on 4 vCPUs
// follows in the same process and passes.
//
// On Linux it also checks that the platform's fault_write() leaves the
// frame's platform register as it was (a synthetic frame).
//
// pthread_create() is replaced here by one that stores the new thread's
// identity 300 ms after the thread started (Darwin's libpthread stores it
// only after the thread may already run): the vCPU's faults, from its
// first milliseconds on, must reach the image's hook all the same. Not in
// a ThreadSanitizer build, whose own pthread_create() must start threads.
//
// runtime-kernel-host-fatal ("fatal"): runs of the image's fatal mode (a
// panic's log line, then the bridge's fatal()) on 1 vCPU and on 2 (vCPU 1
// panics, vCPU 0 idles): each fails within 5 s with "the kernel panicked:
// <the line's message>", no vCPU left running; then the image's checks run
// again in the process and pass.
//
// runtime-kernel-host-stuck ("stuck"): a run of the image's stuck mode on 2
// vCPUs, which never reach a stop point, asked to stop once both started:
// it fails 30 s to 34 s after the request with the vCPUs left running (the
// bound counts from the request for every vCPU), van_kernel_host_running()
// says so (0 before the run), the run's log sink still gets the lines vCPU 1
// logs every 5 s after the run returned, and another run in the process is
// refused.
//
// runtime-kernel-host-pause ("pause"): a pause with no kernel running is
// refused; runs of the image's stop mode on 4 and then 2 vCPUs (a vCPU
// holding a lock across its stop points, another spinning for it without
// a bridge call) paused once their vCPUs started: each pause holds within
// 5 s, a second pause answers 0 at once, and over 2 s paused the process
// uses at most 200 ms of CPU time (getrusage; running, its vCPUs use about
// a core each) and no engine run starts (the statistics' engine runs);
// the resume adds the pause to the suspended time (time_suspended, which
// the kernel adds to its boot and real-time clocks), and the vCPUs run
// again (engine runs and CPU time grow); 20 quick pauses and resumes in a
// row each hold; 200 pauses each right after the last one's resume (no
// wait between) hold with every vCPU parked (the statistics'
// pause_parked), the last of them for 300 ms with no engine run and next
// to no CPU time, and no vCPU stays parked after its resume; a pause
// while a stop is asked for is refused; a stop
// request while paused ends the run with VAN_KERNEL_HOST_STOPPED within
// 5 s, after which nothing is paused and a pause is refused.
//
// The pause's refusals: VAN_KERNEL_HOST_PAUSE_E_NO_RUN with no kernel
// running (before and after the runs), _STOPPING once a stop was asked
// for, _TIMEOUT below, _ENDING in "pause-end".
//
// runtime-kernel-host-pause-stuck ("pause-stuck"): a pause of the image's
// stuck mode on 2 vCPUs (they never reach a stop point) fails after its
// 500 ms timeout with "0 of 2 vCPUs parked at once within 500 ms", the
// request taken back: the vCPUs run on (CPU time grows) and nothing is
// paused. The carriers spin on: the process ends without its exit
// handlers.
//
// runtime-kernel-host-pause-end ("pause-end"): a pause (5 s) asked once
// the image's end mode runs on 2 vCPUs (they leave by themselves 1 s
// after the start, with no stop point on the way, and the run returns the
// guest's reboot) fails with VAN_KERNEL_HOST_PAUSE_E_ENDING ("the run ends
// by itself") within 3 s; the run returns VAN_BRIDGE_REBOOT, nothing is
// paused, and a pause then fails with VAN_KERNEL_HOST_PAUSE_E_NO_RUN.
//
//   van-runtime-test-kernel-host <image> <host page size, 0: the system's>
//       [stall|smp|release|stop|stuck|fatal|pause|pause-stuck|pause-end]
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include "van/kernel_bridge.h"
#include "van/kernel_host.h"
#include "van/runtime/runtime.h"

#ifdef __linux__
#include <ucontext.h>

#include "kernel_host_platform.h"
#endif

#ifdef __APPLE__
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <malloc/malloc.h>
#endif

#ifdef __GLIBC__
#define VAN_TEST_NOEXCEPT noexcept  // as glibc declares it for C++
#else
#define VAN_TEST_NOEXCEPT
#endif

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define VAN_TEST_TSAN 1
#endif
#endif
#if defined(__SANITIZE_THREAD__)
#define VAN_TEST_TSAN 1
#endif

#ifndef VAN_TEST_TSAN
extern "C" int pthread_create(pthread_t* thread, const pthread_attr_t* attr, void* (*fn)(void*),
                              void* arg) VAN_TEST_NOEXCEPT
{
    using create_fn = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
    static const auto real = reinterpret_cast<create_fn>(dlsym(RTLD_NEXT, "pthread_create"));
    if (!real) return EAGAIN;
    pthread_t t{};
    const int rc = real(&t, attr, fn, arg);
    if (rc == 0) {
        usleep(300000);
        *thread = t;
    }
    return rc;
}
#endif

namespace {

// The image's CHECK_* bits (tests/kernel_host/image.c)
constexpr int64_t kAlways = 0x01 | 0x02 | 0x40 | 0x80;  // relocation, alias, timer, fault
constexpr int64_t kFineGrained = 0x04 | 0x08 | 0x10 | 0x20;  // 4 KiB maps and protection
// The stall mode's STALL_* bits; the low 32 bits are spin()'s offset
constexpr int64_t kStallRan = 1ll << 40, kStallTaken = 1ll << 41;
constexpr uint64_t kSpinSize = 256;  // more than spin()'s code

#ifdef __linux__
// The platform register's index in the register file (never named)
constexpr int kPlatformRegister = 18;

// fault_write() resumes with the hook's registers but the platform's
bool platform_register_kept()
{
    ucontext_t uc{};
    for (int i = 0; i < 31; i++) uc.uc_mcontext.regs[i] = 0x1000 + static_cast<uint64_t>(i);
    van_bridge_fault f{};
    for (int i = 0; i < 31; i++) f.x[i] = 0x2000 + static_cast<uint64_t>(i);
    f.pc = 0x4000;
    f.sp = 0x5000;
    van::runtime::kernel::platform::fault_write(&uc, f);
    bool ok = uc.uc_mcontext.pc == 0x4000 && uc.uc_mcontext.sp == 0x5000;
    for (int i = 0; i < 31; i++)
        ok = ok && uc.uc_mcontext.regs[i] == (i == kPlatformRegister ? 0x1000u : 0x2000u) + static_cast<uint64_t>(i);
    return ok;
}
#endif

// The fault of a host thread: an unmapped address the optimizer cannot see
// (a constant one is diagnosed by GCC's -Warray-bounds in optimized builds)
void fault_now()
{
    static volatile uintptr_t unmapped = 8;
    *reinterpret_cast<volatile int*>(unmapped) = 1;
}

constexpr char kRendererThread[] = "van-fault-test";
constexpr char kCallerThread[] = "van-caller-test";

// The thread of a foreign fault: one of the process, one a renderer
// starts, the thread that runs the kernel
enum class Faulting { process, renderer, caller };

void name_thread(const char* name)
{
#ifdef __APPLE__
    pthread_setname_np(name);
#else
    pthread_setname_np(pthread_self(), name);
#endif
}

// The host's log on standard error; the calling thread faults where the
// host logs the run's window calls (after the device runtime's end and
// the window's release)
void fault_at_end_log(void*, const char* text, uint64_t len)
{
    if (write(2, text, len) < 0) return;
    if (std::string(text, len).rfind("van-kernel: window calls:", 0) == 0) fault_now();
}

// A host thread that faults while the kernel spins (this file's
// pthread_create() returns 300 ms after the thread started, the vCPU's
// 300 ms later; the spin lasts 1.5 s): one this thread starts, or (from
// a renderer) one that a thread of the runtime's starts; or the thread
// that runs the kernel, at the run's end
[[noreturn]] void foreign_fault_child(van_kernel_host_options o, int err_fd, Faulting who)
{
    dup2(err_fd, 2);
    if (who == Faulting::caller) {
        // before the process's first run: a host thread with every signal
        // blocked (a caller that did not set set_host_thread_faults(true))
        van::runtime::set_host_thread_faults(false);
        o.log = fault_at_end_log;
        van::runtime::start_host_thread([&o] {
            name_thread(kCallerThread);
            char error[512] = {};
            van_kernel_host_run(&o, error, sizeof(error));
        }).join();
        _exit(0);  // the fault did not end the process
    }
    const bool from_renderer = who == Faulting::renderer;
    std::thread([from_renderer] {
        usleep(1000000);
        if (!from_renderer) fault_now();
        // the run has begun: the runtime's threads have their mask
        van::runtime::start_host_thread([] {
            std::thread([] {
                name_thread(kRendererThread);
                fault_now();
            }).join();
        }).join();
    }).detach();
    char error[512] = {};
    van_kernel_host_run(&o, error, sizeof(error));
    _exit(0);  // the fault did not end the process
}

bool foreign_fault_test(const van_kernel_host_options& o, Faulting who)
{
    int fds[2];
    if (pipe(fds) != 0) return false;
    const pid_t pid = fork();
    if (pid == 0) {
        close(fds[0]);
        foreign_fault_child(o, fds[1], who);
    }
    close(fds[1]);
    std::string err;
    char buf[4096];
    for (ssize_t n; (n = read(fds[0], buf, sizeof(buf))) > 0;) err.append(buf, static_cast<size_t>(n));
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    const size_t at = err.find("van-kernel: fatal SIGSEGV at pc ");
    const size_t end = at == std::string::npos ? std::string::npos : err.find('\n', at);
    const std::string line = at == std::string::npos ? std::string() : err.substr(at, end - at);
    const char* name = who == Faulting::renderer ? kRendererThread : who == Faulting::caller ? kCallerThread : nullptr;
    const bool reported = line.find(", address 0x8,") != std::string::npos &&
                          line.find(", on a host thread (thread ") != std::string::npos &&
                          line.find("; lr 0x") != std::string::npos && line.find(", sp 0x") != std::string::npos &&
                          (!name || line.find(std::string("\"") + name + "\"") != std::string::npos);
    // a sanitizer's report in the child (which still dies of the fault, or
    // exits with the sanitizer's status under halt_on_error): its whole
    // standard error shown, and a failure
    const bool sanitizer = err.find("WARNING: ThreadSanitizer") != std::string::npos ||
                           err.find("ERROR: AddressSanitizer") != std::string::npos ||
                           err.find("runtime error: ") != std::string::npos;
    std::fprintf(stderr, "foreign fault (%s): child %s %d; report %s%s\n",
                 who == Faulting::renderer ? "a renderer's thread"
                 : who == Faulting::caller ? "the thread that runs the kernel, at the run's end"
                                           : "a thread of the process",
                 WIFSIGNALED(status) ? "signal" : "status", WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status),
                 reported ? "found" : "missing", sanitizer ? "; a sanitizer's report in the child" : "");
    if (!line.empty()) std::fprintf(stderr, "  %s\n", line.c_str());
    if (sanitizer) std::fprintf(stderr, "---- the child's standard error\n%s---- end\n", err.c_str());
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV && reported && !sanitizer;
}

int stall_test(van_kernel_host_options& o)
{
    o.cmdline = "mem=4M stall";
    // first, before this process runs a kernel (once per process)
    for (Faulting who : {Faulting::process, Faulting::renderer, Faulting::caller}) {
        if (!foreign_fault_test(o, who)) {
            std::fprintf(stderr, "FAIL: a host thread's fault was not reported before the process died, or the "
                                 "child had a sanitizer's report\n");
            return 1;
        }
    }
    char error[512] = {};
    const int64_t got = van_kernel_host_run(&o, error, sizeof(error));
    if (got < 0) {
        std::fprintf(stderr, "FAIL: %s\n", error);
        return 1;
    }
    van_kernel_host_stats st{};
    st.size = sizeof(st);
    if (van_kernel_host_get_stats(&st) != 0) {
        std::fprintf(stderr, "FAIL: no statistics\n");
        return 1;
    }
    const uint64_t spin = static_cast<uint64_t>(got) & 0xffffffffu;
    std::fprintf(stderr, "stall: result 0x%llx, spin() at kernel+0x%llx; %llu stalls, first sample at kernel+0x%llx\n",
                 static_cast<unsigned long long>(got), static_cast<unsigned long long>(spin),
                 static_cast<unsigned long long>(st.stalls), static_cast<unsigned long long>(st.stall_pc));
    if ((got & (kStallRan | kStallTaken)) != (kStallRan | kStallTaken)) {
        std::fprintf(stderr, "FAIL: the image did not spin with the timer's bit pending\n");
        return 1;
    }
    if (st.stalls != 1 || st.stall_pc < spin || st.stall_pc - spin >= kSpinSize) {
        std::fprintf(stderr, "FAIL: expected one stall reported in spin()\n");
        return 1;
    }

    std::fprintf(stderr, "ok\n");
    return 0;
}

// The image's SMP_* bits (tests/kernel_host/image.c)
constexpr int64_t kSmpAll = 0xff;

// The process's mapped memory: VmSize (Linux); on Darwin the task's
// accessible regions and the kernel host's reservations without access
// (VAN_KERNEL_HOST_DARWIN_VM_TAG; their size also to *reserved), not the
// allocator's regions, whose size goes to *allocator (malloc reserves
// gigabytes without access, untagged, and maps regions of 4 MiB in and at
// times beside them as threads on other cores allocate: a run whose
// threads ran elsewhere may add some)
uint64_t mapped(uint64_t* allocator = nullptr, uint64_t* reserved = nullptr)
{
#ifdef __APPLE__
    uint64_t total = 0, heap = 0, host = 0;
    mach_vm_address_t at = 0;
    for (;;) {
        mach_vm_size_t size = 0;
        vm_region_extended_info_data_t info{};
        mach_msg_type_number_t count = VM_REGION_EXTENDED_INFO_COUNT;
        mach_port_t object = MACH_PORT_NULL;
        if (mach_vm_region(mach_task_self(), &at, &size, VM_REGION_EXTENDED_INFO,
                           reinterpret_cast<vm_region_info_t>(&info), &count, &object) != KERN_SUCCESS)
            break;
        if (object != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), object);
        switch (info.user_tag) {
        case VM_MEMORY_MALLOC:
        case VM_MEMORY_MALLOC_SMALL:
        case VM_MEMORY_MALLOC_LARGE:
        case VM_MEMORY_MALLOC_HUGE:
        case VM_MEMORY_MALLOC_TINY:
        case VM_MEMORY_MALLOC_LARGE_REUSABLE:
        case VM_MEMORY_MALLOC_LARGE_REUSED:
        case VM_MEMORY_MALLOC_NANO:
        case VM_MEMORY_MALLOC_MEDIUM:
            heap += size;
            break;
        case VAN_KERNEL_HOST_DARWIN_VM_TAG:
            host += size;
            total += size;
            break;
        default:
            if (info.protection != VM_PROT_NONE) total += size;
        }
        at += size;
    }
    if (allocator) *allocator = heap;
    if (reserved) *reserved = host;
    return total;
#else
    if (allocator) *allocator = 0;
    if (reserved) *reserved = 0;
    uint64_t kib = 0;
    if (FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), f))
            if (std::sscanf(line, "VmSize: %llu kB", reinterpret_cast<unsigned long long*>(&kib)) == 1) break;
        std::fclose(f);
    }
    return kib << 10;
#endif
}

// The allocator's bytes in use: on Darwin every zone's (the regions above
// are not counted); 0 on Linux, whose VmSize has malloc's growth (its
// large blocks are mappings of their own, the rest the heap's break)
uint64_t allocated()
{
#ifdef __APPLE__
    malloc_statistics_t st{};
    malloc_zone_statistics(nullptr, &st);
    return st.size_in_use;
#else
    return 0;
#endif
}

int smp_test(van_kernel_host_options& o)
{
    o.cmdline = "mem=4M smp";
    o.vcpus = 4;
    char error[512] = {};
    const int64_t got = van_kernel_host_run(&o, error, sizeof(error));
    if (got < 0) {
        std::fprintf(stderr, "FAIL: %s (%lld)\n", error, static_cast<long long>(got));
        return 1;
    }
    van_kernel_host_stats st{};
    st.size = sizeof(st);
    if (van_kernel_host_get_stats(&st) != 0) {
        std::fprintf(stderr, "FAIL: no statistics\n");
        return 1;
    }
    std::fprintf(stderr, "smp: checks 0x%02llx, expected 0x%02llx; %llu of %llu vCPUs started, %llu shootdowns, "
                 "%llu runs stopped, %llu stalls\n",
                 static_cast<unsigned long long>(got), static_cast<unsigned long long>(kSmpAll),
                 static_cast<unsigned long long>(st.vcpus_started), static_cast<unsigned long long>(st.vcpus),
                 static_cast<unsigned long long>(st.shootdowns), static_cast<unsigned long long>(st.shootdown_stops),
                 static_cast<unsigned long long>(st.stalls));
    if (got != kSmpAll || st.vcpus != 4 || st.vcpus_started != 4 || st.shootdowns != 200 ||
        st.shootdown_stops == 0 || st.stalls != 0) {
        std::fprintf(stderr, "FAIL: the checks differ\n");
        return 1;
    }
    std::fprintf(stderr, "ok\n");
    return 0;
}

// The smp mode three times in the process: after the first run, the
// process's mapped memory grows by less than 1 MiB over the next two (the
// host keeps each vCPU's stacks for later runs; a carrier's signal stack
// made anew in each run is 4 x 320 KiB a run), and on Darwin the
// allocator's bytes in use by less than kAllocatedGrowth; the Darwin
// host's window is among the mapped memory (its tag); neither bound
// under ThreadSanitizer
#ifndef VAN_TEST_TSAN
constexpr uint64_t kAllocatedGrowth = 1ull << 20;
#endif
int smp_runs_test(van_kernel_host_options& o)
{
    uint64_t first = 0, first_in_use = 0;
    for (int run = 1; run <= 3; run++) {
        if (smp_test(o)) return 1;
        uint64_t heap = 0, reserved = 0;
        const uint64_t now = mapped(&heap, &reserved);
        const uint64_t in_use = allocated();
        std::fprintf(stderr, "run %d: mapped memory %llu KiB", run, static_cast<unsigned long long>(now >> 10));
        if (reserved)
            std::fprintf(stderr, " (the host's reservations %llu KiB)", static_cast<unsigned long long>(reserved >> 10));
        if (heap)
            std::fprintf(stderr, "; the allocator's regions %llu KiB, not counted, %llu KiB in use",
                         static_cast<unsigned long long>(heap >> 10), static_cast<unsigned long long>(in_use >> 10));
        std::fprintf(stderr, "\n");
#ifdef __APPLE__
        if (!reserved) {
            std::fprintf(stderr, "FAIL: no region with the host's tag %d (its window)\n", VAN_KERNEL_HOST_DARWIN_VM_TAG);
            return 1;
        }
#endif
        if (run == 1) {
            first = now;
            first_in_use = in_use;
        }
#ifndef VAN_TEST_TSAN  // ThreadSanitizer maps state of its own for every new thread
        else if (now > first + (1ull << 20)) {
            std::fprintf(stderr, "FAIL: the runs after the first mapped %lld KiB more\n",
                         static_cast<long long>((static_cast<int64_t>(now) - static_cast<int64_t>(first)) >> 10));
            return 1;
        } else if (in_use > first_in_use + kAllocatedGrowth) {
            std::fprintf(stderr, "FAIL: the runs after the first left %lld KiB more allocated\n",
                         static_cast<long long>((static_cast<int64_t>(in_use) - static_cast<int64_t>(first_in_use)) >> 10));
            return 1;
        }
#endif
    }
    (void)first;
    (void)first_in_use;
    return 0;
}

// The process's resident memory: VmRSS (Linux), the physical footprint
// (Darwin)
uint64_t resident()
{
#ifdef __APPLE__
    task_vm_info_data_t info{};
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) != KERN_SUCCESS)
        return 0;
    return info.phys_footprint;
#else
    uint64_t kib = 0;
    if (FILE* f = std::fopen("/proc/self/status", "r")) {
        char line[256];
        while (std::fgets(line, sizeof(line), f))
            if (std::sscanf(line, "VmRSS: %llu kB", reinterpret_cast<unsigned long long*>(&kib)) == 1) break;
        std::fclose(f);
    }
    return kib << 10;
#endif
}

constexpr int64_t kFillDone = 1ll << 42;

// The host's log lines, on standard error (write(2): from any thread, no
// lock), and the windows it reserved: its "van-kernel: window at 0x..."
// lines
std::atomic<int> g_windows{0};
std::atomic<uint64_t> g_window_base{0};

void log_windows(void*, const char* text, uint64_t len)
{
    for (uint64_t done = 0; done < len;) {
        const ssize_t n = write(2, text + done, static_cast<size_t>(len - done));
        if (n <= 0) break;
        done += static_cast<uint64_t>(n);
    }
    static constexpr char kWindow[] = "van-kernel: window at 0x";
    constexpr uint64_t kPrefix = sizeof(kWindow) - 1;
    if (len <= kPrefix || std::memcmp(text, kWindow, kPrefix) != 0) return;
    uint64_t base = 0;
    for (uint64_t i = kPrefix; i < len; i++) {
        const char c = text[i];
        const int digit = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (digit < 0) break;
        base = base << 4 | static_cast<uint64_t>(digit);
    }
    g_window_base.store(base);
    g_windows.fetch_add(1);
}

int release_test(van_kernel_host_options o)
{
    o.log = log_windows;
    // RAM of each run, and whether the host reserves a window for it (the
    // first; the fifth, larger than the window there is; the fourth grows
    // back into the first's reservation)
    constexpr struct {
        const char* cmdline;
        bool new_window;
    } kRuns[] = {{"mem=64M fill", true},
                 {"mem=64M fill", false},
                 {"mem=48M fill", false},
                 {"mem=64M fill", false},
                 {"mem=96M fill", true},
                 {"mem=64M fill", false}};
    int run = 0;
    for (const auto& r : kRuns) {
        run++;
        o.cmdline = r.cmdline;
        const int windows = g_windows.load();
        const uint64_t window = g_window_base.load();
        const uint64_t before = resident();
        char error[512] = {};
        const int64_t got = van_kernel_host_run(&o, error, sizeof(error));
        const uint64_t after = resident();
        if (got < 0 || !(got & kFillDone)) {
            std::fprintf(stderr, "FAIL: run %d: %s (0x%llx)\n", run, got < 0 ? error : "the image did not fill RAM",
                         static_cast<unsigned long long>(got));
            return 1;
        }
        const uint64_t filled = static_cast<uint64_t>(got & 0xffffffff) << 20;
        const int64_t grew = static_cast<int64_t>(after) - static_cast<int64_t>(before);
        std::fprintf(stderr, "run %d: RAM written %llu MiB; resident before the run %llu KiB, after %llu KiB\n", run,
                     static_cast<unsigned long long>(filled >> 20), static_cast<unsigned long long>(before >> 10),
                     static_cast<unsigned long long>(after >> 10));
        if (filled < (16ull << 20) || grew > static_cast<int64_t>(filled / 4)) {
            std::fprintf(stderr, "FAIL: run %d: the run's RAM stayed resident (%lld KiB more)\n", run,
                         static_cast<long long>(grew >> 10));
            return 1;
        }
        const int reserved = g_windows.load() - windows;
        std::fprintf(stderr, "run %d (%s): %d windows reserved, the window at 0x%llx\n", run, r.cmdline, reserved,
                     static_cast<unsigned long long>(g_window_base.load()));
        if (reserved != (r.new_window ? 1 : 0) || (!r.new_window && g_window_base.load() != window)) {
            std::fprintf(stderr, "FAIL: run %d: %s\n", run,
                         r.new_window ? "no new window for a larger layout"
                                      : "a new window although the one there is holds the layout");
            return 1;
        }
    }
    std::fprintf(stderr, "ok\n");
    return 0;
}

uint64_t now_ns()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// Ends the run in progress once its vCPUs started (another thread): the
// time of the request, or 0 if there was none
uint64_t stop_when_started(uint64_t vcpus, std::atomic<uint64_t>* asked)
{
    for (int i = 0; i < 5000; i++) {
        van_kernel_host_stats st{};
        st.size = sizeof(st);
        if (van_kernel_host_get_stats(&st) == 0 && st.vcpus_started == vcpus) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const uint64_t t = now_ns();
    if (van_kernel_host_request_stop() != 0) return 0;
    asked->store(t);
    return t;
}

int stop_test(van_kernel_host_options o)
{
    // 128 MiB written per run: far above what the run's threads leave (a
    // ThreadSanitizer build's own state included)
    o.cmdline = "mem=256M stop";
    for (uint64_t vcpus : {4u, 2u}) {
        o.vcpus = vcpus;
        const uint64_t before = resident();
        std::atomic<uint64_t> asked{0};
        std::thread stopper([&] { stop_when_started(vcpus, &asked); });
        char error[512] = {};
        const int64_t got = van_kernel_host_run(&o, error, sizeof(error));
        const uint64_t done = now_ns();
        stopper.join();
        const uint64_t after = resident();
        van_kernel_host_stats st{};
        st.size = sizeof(st);
        van_kernel_host_get_stats(&st);
        const uint64_t ms = asked.load() ? (done - asked.load()) / 1000000ull : 0;
        const int64_t grew = static_cast<int64_t>(after) - static_cast<int64_t>(before);
        std::fprintf(stderr, "stop on %llu vCPUs: result %lld, %llu of %llu vCPUs started, ended %llu ms after the "
                     "request; resident before %llu KiB, after %llu KiB\n",
                     static_cast<unsigned long long>(vcpus), static_cast<long long>(got),
                     static_cast<unsigned long long>(st.vcpus_started), static_cast<unsigned long long>(st.vcpus),
                     static_cast<unsigned long long>(ms), static_cast<unsigned long long>(before >> 10),
                     static_cast<unsigned long long>(after >> 10));
        if (got != VAN_KERNEL_HOST_STOPPED) {
            std::fprintf(stderr, "FAIL: the run did not end on the stop request: %s\n", got < 0 ? error : "");
            return 1;
        }
        if (!asked.load() || st.vcpus_started != vcpus || ms > 5000) {
            std::fprintf(stderr, "FAIL: no stop request with every vCPU started, or a slow stop\n");
            return 1;
        }
        if (grew > static_cast<int64_t>(32ull << 20)) {
            std::fprintf(stderr, "FAIL: the run's RAM stayed resident (%lld KiB more)\n",
                         static_cast<long long>(grew >> 10));
            return 1;
        }
        if (van_kernel_host_request_stop() != -1) {
            std::fprintf(stderr, "FAIL: a stop request was taken with no kernel running\n");
            return 1;
        }
    }
    return smp_test(o);
}

// The process's CPU time so far (user and system, every thread), in ns
uint64_t cpu_ns()
{
    rusage ru{};
    getrusage(RUSAGE_SELF, &ru);
    auto ns = [](const timeval& t) {
        return static_cast<uint64_t>(t.tv_sec) * 1000000000ull + static_cast<uint64_t>(t.tv_usec) * 1000ull;
    };
    return ns(ru.ru_utime) + ns(ru.ru_stime);
}

van_kernel_host_stats host_stats()
{
    van_kernel_host_stats st{};
    st.size = sizeof(st);
    van_kernel_host_get_stats(&st);
    return st;
}

bool wait_started(uint64_t vcpus)
{
    for (int i = 0; i < 5000; i++) {
        if (host_stats().vcpus_started == vcpus) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

// The pauses of one run of the stop mode (on the controller thread while
// the run is on the test's), then its stop while paused: a failure's text,
// or "" with *asked the time of the stop request
std::string pause_run(uint64_t vcpus, std::atomic<uint64_t>* asked)
{
    char error[256] = {};
    if (!wait_started(vcpus)) return "the run did not start its vCPUs";
    // vCPU 0 in its guest loop (after its fill of RAM)
    for (int i = 0; i < 5000 && host_stats().engine_runs < 1000; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (host_stats().engine_runs < 1000) return "no guest loop on the engine";
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    // a pause that holds, and a second one that answers at once
    uint64_t t0 = now_ns();
    if (van_kernel_host_pause(5000, error, sizeof(error)) != 0) return std::string("pause: ") + error;
    const uint64_t pause_ms = (now_ns() - t0) / 1000000ull;
    if (!van_kernel_host_paused()) return "not paused after the pause";
    t0 = now_ns();
    if (van_kernel_host_pause(5000, error, sizeof(error)) != 0 || now_ns() - t0 > 50'000'000ull)
        return "a second pause did not answer 0 at once";
    // 2 s paused: no engine run, next to no CPU time
    const van_kernel_host_stats before = host_stats();
    const uint64_t cpu0 = cpu_ns();
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const uint64_t paused_cpu_ms = (cpu_ns() - cpu0) / 1000000ull;
    const van_kernel_host_stats during = host_stats();
    if (van_kernel_host_resume() != 0) return "the resume failed";
    const van_kernel_host_stats after = host_stats();
    if (van_kernel_host_paused()) return "paused after the resume";
    const uint64_t cpu1 = cpu_ns();
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    const uint64_t running_cpu_ms = (cpu_ns() - cpu1) / 1000000ull;
    const van_kernel_host_stats later = host_stats();
    std::fprintf(stderr,
                 "pause on %llu vCPUs: held in %llu ms; 2 s paused: %llu ms of CPU time, engine runs %llu -> %llu; "
                 "suspended %llu -> %llu ms, pauses %llu -> %llu; 500 ms resumed: %llu ms of CPU time, engine runs "
                 "%llu -> %llu\n",
                 static_cast<unsigned long long>(vcpus), static_cast<unsigned long long>(pause_ms),
                 static_cast<unsigned long long>(paused_cpu_ms), static_cast<unsigned long long>(before.engine_runs),
                 static_cast<unsigned long long>(during.engine_runs),
                 static_cast<unsigned long long>(before.suspended_ns / 1000000ull),
                 static_cast<unsigned long long>(after.suspended_ns / 1000000ull),
                 static_cast<unsigned long long>(before.pauses), static_cast<unsigned long long>(after.pauses),
                 static_cast<unsigned long long>(running_cpu_ms), static_cast<unsigned long long>(after.engine_runs),
                 static_cast<unsigned long long>(later.engine_runs));
    if (during.engine_runs != before.engine_runs) return "an engine run started while paused";
    if (paused_cpu_ms > 200) return "the process used CPU time while paused";
    if (after.pauses != before.pauses + 1 || after.paused_ns < 2'000'000'000ull + before.paused_ns ||
        after.suspended_ns < before.suspended_ns + 2'000'000'000ull)
        return "the pause is not in the suspended time";
    if (later.engine_runs <= after.engine_runs || running_cpu_ms < 100) return "the vCPUs did not run again";
    // quick pauses and resumes in a row
    for (int i = 0; i < 20; i++) {
        if (van_kernel_host_pause(5000, error, sizeof(error)) != 0)
            return "quick pause " + std::to_string(i) + ": " + error;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        van_kernel_host_resume();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    if (host_stats().pauses != after.pauses + 20) return "the quick pauses were not counted";
    // pauses right after their resumes (the vCPUs of the last one may not
    // have left their stop points yet): each holds with every vCPU parked
    for (int i = 0; i < 200; i++) {
        if (van_kernel_host_pause(1000, error, sizeof(error)) != 0)
            return "back-to-back pause " + std::to_string(i) + ": " + error;
        const uint64_t parked = host_stats().pause_parked;
        if (parked != vcpus)
            return "back-to-back pause " + std::to_string(i) + ": held with " + std::to_string(parked) + " of " +
                   std::to_string(vcpus) + " vCPUs parked";
        van_kernel_host_resume();
    }
    // and the last of them keeps the guest still
    {
        if (van_kernel_host_pause(1000, error, sizeof(error)) != 0)
            return std::string("the back-to-back pause that stays: ") + error;
        const uint64_t runs0 = host_stats().engine_runs, c0 = cpu_ns();
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        const uint64_t ms = (cpu_ns() - c0) / 1000000ull, runs1 = host_stats().engine_runs;
        const uint64_t parked = host_stats().pause_parked;
        van_kernel_host_resume();
        std::fprintf(stderr,
                     "pause on %llu vCPUs: 200 pauses right after their resumes held with every vCPU parked; the "
                     "last one: 300 ms paused, %llu ms of CPU time, engine runs %llu -> %llu, %llu vCPUs parked\n",
                     static_cast<unsigned long long>(vcpus), static_cast<unsigned long long>(ms),
                     static_cast<unsigned long long>(runs0), static_cast<unsigned long long>(runs1),
                     static_cast<unsigned long long>(parked));
        if (runs1 != runs0 || ms > 60 || parked != vcpus) return "the back-to-back pause did not keep the guest still";
    }
    for (int i = 0; i < 1000 && host_stats().pause_parked != 0; i++)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    if (host_stats().pause_parked != 0) return "vCPUs still parked 1 s after the resume";
    // a stop while paused ends the run
    if (van_kernel_host_pause(5000, error, sizeof(error)) != 0) return std::string("the last pause: ") + error;
    asked->store(now_ns());
    if (van_kernel_host_request_stop() != 0) return "the stop request was refused while paused";
    // a pause while the stop is asked for
    if (van_kernel_host_pause(1000, error, sizeof(error)) != VAN_KERNEL_HOST_PAUSE_E_STOPPING)
        return "a pause while stopping was not refused as STOPPING";
    std::fprintf(stderr, "pause while stopping: %s\n", error);
    return "";
}

int pause_test(van_kernel_host_options o)
{
    char error[256] = {};
    if (van_kernel_host_pause(1000, error, sizeof(error)) != VAN_KERNEL_HOST_PAUSE_E_NO_RUN ||
        !std::strstr(error, "no kernel runs") || van_kernel_host_paused() || van_kernel_host_resume() != 0) {
        std::fprintf(stderr, "FAIL: a pause with no kernel running was taken (%s)\n", error);
        return 1;
    }
    o.cmdline = "mem=64M stop";
    for (uint64_t vcpus : {4u, 2u}) {
        o.vcpus = vcpus;
        std::atomic<uint64_t> asked{0};
        std::string failure;
        std::thread controller([&] {
            failure = pause_run(vcpus, &asked);
            // a failure leaves the run running: stop it
            if (!failure.empty()) {
                van_kernel_host_resume();
                van_kernel_host_request_stop();
            }
        });
        char run_error[512] = {};
        const int64_t got = van_kernel_host_run(&o, run_error, sizeof(run_error));
        const uint64_t done = now_ns();
        controller.join();
        if (!failure.empty()) {
            std::fprintf(stderr, "FAIL: %s\n", failure.c_str());
            return 1;
        }
        const uint64_t ms = (done - asked.load()) / 1000000ull;
        std::fprintf(stderr, "pause on %llu vCPUs: the stop while paused: result %lld, ended %llu ms after it\n",
                     static_cast<unsigned long long>(vcpus), static_cast<long long>(got),
                     static_cast<unsigned long long>(ms));
        if (got != VAN_KERNEL_HOST_STOPPED || ms > 5000) {
            std::fprintf(stderr, "FAIL: the stop while paused did not end the run within 5 s: %s\n", run_error);
            return 1;
        }
        if (van_kernel_host_paused() ||
            van_kernel_host_pause(1000, error, sizeof(error)) != VAN_KERNEL_HOST_PAUSE_E_NO_RUN) {
            std::fprintf(stderr, "FAIL: paused, or a pause taken, after the run\n");
            return 1;
        }
    }
    std::fprintf(stderr, "ok\n");
    return 0;
}

// A pause while the run ends by itself (the end mode: its vCPUs leave
// with no stop point on the way) fails when they have left; the run's
// result is the guest's (a reboot), and nothing stays paused
int pause_end_test(van_kernel_host_options o)
{
    o.cmdline = "mem=4M end reboot";
    o.vcpus = 2;
    o.stall_ms = UINT64_MAX;
    std::string failure;
    std::thread controller([&] {
        if (!wait_started(2)) {
            failure = "the run did not start 2 vCPUs";
            return;
        }
        char error[256] = {};
        const uint64_t t0 = now_ns();
        const int p = van_kernel_host_pause(5000, error, sizeof(error));
        const uint64_t ms = (now_ns() - t0) / 1000000ull;
        std::fprintf(stderr, "pause-end: %d after %llu ms (%s)\n", p, static_cast<unsigned long long>(ms), error);
        if (p != VAN_KERNEL_HOST_PAUSE_E_ENDING || !std::strstr(error, "the run ends by itself") || ms > 3000)
            failure = "the pause during the run's own end did not fail with ENDING when its vCPUs left";
        else if (van_kernel_host_paused())
            failure = "paused after the refused pause";
    });
    char run_error[512] = {};
    const int64_t got = van_kernel_host_run(&o, run_error, sizeof(run_error));
    controller.join();
    char error[256] = {};
    const int after = van_kernel_host_pause(1000, error, sizeof(error));
    std::fprintf(stderr, "pause-end: the run returned %lld (%s); a pause then %d (%s)\n", static_cast<long long>(got),
                 run_error, after, error);
    if (failure.empty() && got != VAN_BRIDGE_REBOOT) failure = "the run did not return the guest's reboot";
    if (failure.empty() && (after != VAN_KERNEL_HOST_PAUSE_E_NO_RUN || van_kernel_host_paused()))
        failure = "a pause after the run was not refused as NO_RUN";
    if (!failure.empty()) {
        std::fprintf(stderr, "FAIL: %s\n", failure.c_str());
        return 1;
    }
    std::fprintf(stderr, "ok\n");
    return 0;
}

// A pause of vCPUs that never reach a stop point (the stuck mode) fails at
// its timeout and leaves them running; the process ends without its exit
// handlers (the carriers still spin)
[[noreturn]] void pause_stuck_test(van_kernel_host_options o)
{
    o.cmdline = "mem=4M stuck";
    o.vcpus = 2;
    o.stall_ms = UINT64_MAX;
    int rc = 0;
    std::thread controller([&] {
        if (!wait_started(2)) {
            std::fprintf(stderr, "FAIL: the run did not start 2 vCPUs\n");
            rc = 1;
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            char error[256] = {};
            const uint64_t t0 = now_ns();
            const int p = van_kernel_host_pause(500, error, sizeof(error));
            const uint64_t ms = (now_ns() - t0) / 1000000ull;
            const uint64_t cpu0 = cpu_ns();
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const uint64_t cpu_ms = (cpu_ns() - cpu0) / 1000000ull;
            std::fprintf(stderr, "pause-stuck: %d after %llu ms (%s); then %llu ms of CPU time in 500 ms\n", p,
                         static_cast<unsigned long long>(ms), error, static_cast<unsigned long long>(cpu_ms));
            if (p != VAN_KERNEL_HOST_PAUSE_E_TIMEOUT ||
                !std::strstr(error, "0 of 2 vCPUs parked at once within 500 ms") || ms < 500 || ms > 1500) {
                std::fprintf(stderr, "FAIL: the pause did not fail at its timeout with the reason\n");
                rc = 1;
            } else if (van_kernel_host_paused() || cpu_ms < 300) {
                std::fprintf(stderr, "FAIL: the vCPUs do not run on after the failed pause\n");
                rc = 1;
            }
        }
        if (!rc) std::fprintf(stderr, "ok\n");
        std::fflush(stderr);
        _exit(rc);
    });
    char error[512] = {};
    van_kernel_host_run(&o, error, sizeof(error));
    controller.join();
    _exit(1);
}

// Runs of the image's fatal mode (a panic: its log line, then the bridge's
// fatal()) on 1 vCPU and on 2 (vCPU 1 panics while vCPU 0 idles): each
// fails within 5 s with the panic's message as its error, nothing runs
// after it (van_kernel_host_running() 0) and its RAM is given back; then
// the image's checks in the same process pass. Before the run's end the
// panic ended the process.
int fatal_test(van_kernel_host_options o, int64_t want)
{
    o.cmdline = "mem=64M fatal";
    for (uint64_t vcpus : {1u, 2u}) {
        o.vcpus = vcpus;
        char error[512] = {};
        const uint64_t t0 = now_ns();
        const int64_t got = van_kernel_host_run(&o, error, sizeof(error));
        const uint64_t ms = (now_ns() - t0) / 1000000ull;
        std::fprintf(stderr, "fatal on %llu vCPUs: result %lld (%s) after %llu ms\n",
                     static_cast<unsigned long long>(vcpus), static_cast<long long>(got), error,
                     static_cast<unsigned long long>(ms));
        const std::string expected = "the kernel panicked: van-kernel-test: the stand-in panics on vCPU " +
                                     std::to_string(vcpus - 1);
        if (got != -1 || expected != error) {
            std::fprintf(stderr, "FAIL: the run did not fail with the panic's message (%s)\n", expected.c_str());
            return 1;
        }
        if (ms > 5000 || van_kernel_host_running() != 0) {
            std::fprintf(stderr, "FAIL: a slow end, or a vCPU still runs\n");
            return 1;
        }
    }
    o.cmdline = "mem=4M";
    o.vcpus = 1;
    char error[512] = {};
    const int64_t got = van_kernel_host_run(&o, error, sizeof(error));
    std::fprintf(stderr, "the checks after the panics: 0x%02llx (%s), expected 0x%02llx\n",
                 static_cast<unsigned long long>(got), got < 0 ? error : "", static_cast<unsigned long long>(want));
    if (got != want) {
        std::fprintf(stderr, "FAIL: the process did not run the kernel again\n");
        return 1;
    }
    std::fprintf(stderr, "ok\n");
    return 0;
}

// The lines of the stuck mode's vCPU 1 the run's log sink got
std::atomic<uint64_t> g_stuck_lines{0};

void stuck_log(void*, const char* text, uint64_t len)
{
    static const char kLine[] = "van-kernel-test: vCPU 1 still spins";
    if (len >= sizeof(kLine) - 1 && std::memcmp(text, kLine, sizeof(kLine) - 1) == 0)
        g_stuck_lines.fetch_add(1, std::memory_order_relaxed);
    while (len) {
        const ssize_t n = ::write(2, text, len);
        if (n <= 0) return;
        text += n;
        len -= static_cast<uint64_t>(n);
    }
}

// A run whose two vCPUs never reach a stop point (the image's stuck mode),
// asked to stop: van_kernel_host_run() returns -1 between 30 s and 34 s
// after the request (vCPU 0's carrier and the others count from the
// request), van_kernel_host_running() stays 1, vCPU 1's lines still reach
// the run's log sink, and the process runs no kernel again. The carriers
// still spin: the process ends without its exit handlers.
[[noreturn]] void stuck_test(van_kernel_host_options o)
{
    o.cmdline = "mem=4M stuck";
    o.vcpus = 2;
    o.stall_ms = UINT64_MAX;  // no stall reports of the spinning vCPUs
    o.log = stuck_log;
    if (van_kernel_host_running() != 0) {
        std::fprintf(stderr, "FAIL: van_kernel_host_running() before any run\n");
        _exit(1);
    }
    std::atomic<uint64_t> asked{0};
    std::thread stopper([&] { stop_when_started(2, &asked); });
    char error[512] = {};
    const int64_t got = van_kernel_host_run(&o, error, sizeof(error));
    const uint64_t done = now_ns();
    stopper.join();
    const uint64_t ms = asked.load() ? (done - asked.load()) / 1000000ull : 0;
    std::fprintf(stderr, "stuck: result %lld (%s), ended %llu ms after the request\n", static_cast<long long>(got),
                 error, static_cast<unsigned long long>(ms));
    int rc = 0;
    if (got != -1 || !std::strstr(error, "did not leave the kernel")) {
        std::fprintf(stderr, "FAIL: the run did not fail on the vCPUs that did not leave\n");
        rc = 1;
    } else if (!asked.load() || ms < 30000 || ms > 34000) {
        std::fprintf(stderr, "FAIL: the run did not give up 30 s after the stop request\n");
        rc = 1;
    } else if (van_kernel_host_running() != 1) {
        std::fprintf(stderr, "FAIL: van_kernel_host_running() is not 1 with a vCPU left running\n");
        rc = 1;
    } else {
        char again[512] = {};
        if (van_kernel_host_run(&o, again, sizeof(again)) != -1 || !std::strstr(again, "a kernel runs")) {
            std::fprintf(stderr, "FAIL: another run was not refused: %s\n", again);
            rc = 1;
        }
        // vCPU 1 logs every 5 s: its next line within 12 s
        const uint64_t lines = g_stuck_lines.load(std::memory_order_relaxed);
        const uint64_t until = now_ns() + 12'000'000'000ull;
        while (g_stuck_lines.load(std::memory_order_relaxed) <= lines && now_ns() < until) usleep(10000);
        std::fprintf(stderr, "stuck: vCPU 1's lines: %llu at the run's return, %llu then\n",
                     static_cast<unsigned long long>(lines),
                     static_cast<unsigned long long>(g_stuck_lines.load(std::memory_order_relaxed)));
        if (g_stuck_lines.load(std::memory_order_relaxed) <= lines) {
            std::fprintf(stderr, "FAIL: no line of the vCPU that still runs after the run returned\n");
            rc = 1;
        }
    }
    if (!rc) std::fprintf(stderr, "ok\n");
    std::fflush(stderr);
    _exit(rc);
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
    const bool stall = argc == 4 && std::strcmp(argv[3], "stall") == 0;
    const bool smp = argc == 4 && std::strcmp(argv[3], "smp") == 0;
    const bool release = argc == 4 && std::strcmp(argv[3], "release") == 0;
    const bool stop = argc == 4 && std::strcmp(argv[3], "stop") == 0;
    const bool stuck = argc == 4 && std::strcmp(argv[3], "stuck") == 0;
    const bool fatal = argc == 4 && std::strcmp(argv[3], "fatal") == 0;
    const bool pause = argc == 4 && std::strcmp(argv[3], "pause") == 0;
    const bool pause_stuck = argc == 4 && std::strcmp(argv[3], "pause-stuck") == 0;
    const bool pause_end = argc == 4 && std::strcmp(argv[3], "pause-end") == 0;
    if (argc != 3 && !stall && !smp && !release && !stop && !stuck && !fatal && !pause && !pause_stuck &&
        !pause_end) {
        std::fprintf(stderr, "usage: van-runtime-test-kernel-host <image> <host page> "
                             "[stall|smp|release|stop|stuck|fatal|pause|pause-stuck|pause-end]\n");
        return 2;
    }
    van_kernel_host_options o{};
    o.size = sizeof(o);
    o.image = argv[1];
    o.cmdline = "mem=4M";
    o.host_page_size = std::strtoull(argv[2], nullptr, 0);
    o.vmalloc_size = 64ull << 20;
    // the stall watchdog: 200 ms for the stall mode's 1.5 s loop; 1 s,
    // which nothing of the normal run comes near, otherwise
    o.stall_ms = stall ? 200 : 1000;
    if (smp) return smp_runs_test(o);
    if (stall) return stall_test(o);
    if (release) return release_test(o);
    if (stop) return stop_test(o);
    if (stuck) stuck_test(o);
    if (pause) return pause_test(o);
    if (pause_stuck) pause_stuck_test(o);
    if (pause_end) return pause_end_test(o);
#ifdef __linux__
    if (!platform_register_kept()) {
        std::fprintf(stderr, "FAIL: fault_write() changed the frame's platform register\n");
        return 1;
    }
#endif
    const uint64_t page = o.host_page_size ? o.host_page_size : static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    // 4 KiB requests succeed only on a host whose pages are 4 KiB
    const int64_t want = kAlways | (page <= 4096 ? kFineGrained : 0);
    if (fatal) return fatal_test(o, want);

    char error[512] = {};
    const int64_t got = van_kernel_host_run(&o, error, sizeof(error));
    if (got < 0) {
        std::fprintf(stderr, "FAIL: %s\n", error);
        return 1;
    }
    std::fprintf(stderr, "host page %llu: checks 0x%02llx, expected 0x%02llx\n",
                 static_cast<unsigned long long>(page), static_cast<unsigned long long>(got),
                 static_cast<unsigned long long>(want));
    if (got != want) {
        std::fprintf(stderr, "FAIL: the checks differ\n");
        return 1;
    }
    // the image maps four times and protects once (twice when that
    // succeeds); at 16 KiB the three 4 KiB maps and the protection are refused
    van_kernel_host_stats st{};
    st.size = sizeof(st);
    if (van_kernel_host_get_stats(&st) != 0) {
        std::fprintf(stderr, "FAIL: no window statistics\n");
        return 1;
    }
    const bool fine = page <= 4096;
    std::fprintf(stderr, "window calls: %llu map, %llu unmap, %llu protect, %llu discard; %llu refused\n",
                 static_cast<unsigned long long>(st.maps), static_cast<unsigned long long>(st.unmaps),
                 static_cast<unsigned long long>(st.protects), static_cast<unsigned long long>(st.discards),
                 static_cast<unsigned long long>(st.refused));
    if (st.maps != 4 || st.unmaps != 0 || st.protects != (fine ? 2u : 1u) || st.discards != 0 ||
        st.refused != (fine ? 0u : 4u) || st.stalls != 0) {
        std::fprintf(stderr, "FAIL: unexpected window statistics\n");
        return 1;
    }
    std::fprintf(stderr, "ok\n");
    return 0;
}
