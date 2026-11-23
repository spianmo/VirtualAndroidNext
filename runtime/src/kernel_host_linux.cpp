// SPDX-License-Identifier: GPL-2.0-or-later
//
// The freestanding kernel's host on Linux (kernel_host_platform.h): the
// text is mapped read-only and executable from the image file, RAM is one
// shared memory file (memfd), the timer a thread on a condition variable,
// the vCPU's idle wait a futex on the pending word. With a host page size
// of 16 KiB the common part refuses every call an Apple host would.
#include "kernel_host_platform.h"

#include <fcntl.h>
#include <linux/futex.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/uio.h>
#include <ucontext.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <mutex>
#include <thread>
#include <vector>

#include "cpu_classes.h"
#include "van/runtime/runtime.h"

namespace van::runtime::kernel::platform {
namespace {

constexpr size_t kGuard = 64u << 10;
// The window is reserved from 1 TiB up (the kernel's user address space
// is [0, 2^39))
constexpr uint64_t kWindowHint = 1ull << 40;

int g_ram_fd = -1;

uint64_t now_ns(clockid_t clock)
{
    timespec ts{};
    clock_gettime(clock, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000000000ull + static_cast<uint64_t>(ts.tv_nsec);
}

int prot_of(uint64_t prot)
{
    return ((prot & VAN_BRIDGE_PROT_READ) ? PROT_READ : 0) | ((prot & VAN_BRIDGE_PROT_WRITE) ? PROT_WRITE : 0);
}

// the timer
struct Timer {
    std::mutex lock;
    std::condition_variable cv;
    uint64_t deadline = 0;
    uint64_t period = 0;
    bool stop = false;
    void (*expired)() = nullptr;
    std::thread thread;
};

Timer g_timer;

void timer_loop()
{
    std::unique_lock<std::mutex> lock(g_timer.lock);
    while (!g_timer.stop) {
        if (!g_timer.deadline) {
            g_timer.cv.wait(lock);
            continue;
        }
        const uint64_t now = now_ns(CLOCK_MONOTONIC);
        if (now < g_timer.deadline) {
            // std::chrono::steady_clock is CLOCK_MONOTONIC
            g_timer.cv.wait_for(lock, std::chrono::nanoseconds(g_timer.deadline - now));
            continue;
        }
        if (g_timer.period) {
            g_timer.deadline += g_timer.period;
            if (g_timer.deadline <= now) g_timer.deadline = now + g_timer.period;
        } else {
            g_timer.deadline = 0;
        }
        // without the lock: the callback may arm the timer again
        lock.unlock();
        g_timer.expired();
        lock.lock();
    }
}

}  // namespace

int64_t linux_errno(int host_errno) { return host_errno; }

uint64_t system_page() { return static_cast<uint64_t>(sysconf(_SC_PAGESIZE)); }

namespace {

// A number from a sysfs file (base 0: decimal or 0x), or -1
int64_t sysfs_number(const char* path)
{
    FILE* f = std::fopen(path, "r");
    if (!f) return -1;
    char text[64] = {};
    const bool ok = std::fgets(text, sizeof(text), f) != nullptr;
    std::fclose(f);
    if (!ok) return -1;
    char* end = nullptr;
    errno = 0;
    const unsigned long long v = std::strtoull(text, &end, 0);
    return end == text || errno ? -1 : static_cast<int64_t>(v);
}

// The online CPUs' numbers (/sys/devices/system/cpu/online: "0-3,8-11";
// 0.. the online count where it cannot be read)
std::vector<long> online_cpus()
{
    std::vector<long> cpus;
    if (FILE* f = std::fopen("/sys/devices/system/cpu/online", "r")) {
        char text[1024] = {};
        const bool ok = std::fgets(text, sizeof(text), f) != nullptr;
        std::fclose(f);
        for (const char* p = ok ? text : ""; *p >= '0' && *p <= '9';) {
            char* end = nullptr;
            const long lo = std::strtol(p, &end, 10);
            long hi = lo;
            if (*end == '-') hi = std::strtol(end + 1, &end, 10);
            for (long c = lo; c <= hi && cpus.size() < 4096; c++) cpus.push_back(c);
            p = *end == ',' ? end + 1 : end;
        }
    }
    if (cpus.empty())
        for (long c = 0; c < sysconf(_SC_NPROCESSORS_ONLN); c++) cpus.push_back(c);
    return cpus;
}

}  // namespace

unsigned performance_cores()
{
    std::vector<CpuDesc> cpus;
    for (long cpu : online_cpus()) {
        char path[128];
        CpuDesc d;
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%ld/cpu_capacity", cpu);
        d.capacity = sysfs_number(path);
        std::snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%ld/regs/identification/midr_el1", cpu);
        d.midr = sysfs_number(path);
        cpus.push_back(d);
    }
    return performance_cores_of(cpus);
}

bool open_image(const char* path, ImageData& out, std::string* why)
{
    const int fd = ::open(path, O_RDONLY | O_CLOEXEC);
    struct stat st{};
    if (fd < 0 || fstat(fd, &st) != 0) {
        if (fd >= 0) ::close(fd);
        return why && (*why = std::string(path) + ": " + std::strerror(errno), false);
    }
    out.owned.resize(static_cast<size_t>(st.st_size));
    size_t done = 0;
    while (done < out.owned.size()) {
        const ssize_t n = ::read(fd, out.owned.data() + done, out.owned.size() - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            ::close(fd);
            return why && (*why = std::string(path) + ": short read", false);
        }
        done += static_cast<size_t>(n);
    }
    ::close(fd);
    out.data = out.owned.data();
    out.size = out.owned.size();
    out.path = path;
    return true;
}

uint8_t* reserve_window(uint64_t size, uint64_t page, uint64_t lo, uint64_t hi, std::string* why)
{
    // with room to align the base to the host page; from 1 TiB, or from lo
    // when that is higher (a file above the window)
    const uint64_t len = size + page;
    const uint64_t hint = lo > kWindowHint ? (lo + page - 1) & ~(page - 1) : kWindowHint;
    void* p = mmap(reinterpret_cast<void*>(hint), len, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED)
        p = mmap(reinterpret_cast<void*>(hint), len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED) {
        if (why) *why = "cannot reserve the window";
        return nullptr;
    }
    const uint64_t base = (reinterpret_cast<uint64_t>(p) + page - 1) & ~(page - 1);
    if (base < lo || base + size > hi) {
        munmap(p, len);
        if (why) *why = "the window lies outside the kernel's reach (above its user address space, below 2^48)";
        return nullptr;
    }
    return reinterpret_cast<uint8_t*>(base);
}

bool map_text(const ImageData& image, uint8_t* base, uint64_t len, std::string* why)
{
    const int fd = ::open(image.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return why && (*why = image.path + ": " + std::strerror(errno), false);
    void* t = mmap(base, len, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, fd, 0);
    ::close(fd);
    if (t == MAP_FAILED) return why && (*why = std::string("mapping the text: ") + std::strerror(errno), false);
    return true;
}

bool create_ram(uint8_t* at, uint64_t size, std::string* why)
{
    g_ram_fd = memfd_create("van-ram", MFD_CLOEXEC);
    if (g_ram_fd < 0 || ftruncate(g_ram_fd, static_cast<off_t>(size)) != 0)
        return why && (*why = std::string("RAM: ") + std::strerror(errno), false);
    void* r = mmap(at, size, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, g_ram_fd, 0);
    if (r == MAP_FAILED) return why && (*why = std::string("mapping RAM: ") + std::strerror(errno), false);
    return true;
}

void release_ram(uint8_t* at, uint64_t size)
{
    unmap(reinterpret_cast<uint64_t>(at), size);
    if (g_ram_fd >= 0) close(g_ram_fd);
    g_ram_fd = -1;
}

int64_t map_ram(uint64_t addr, uint64_t offset, uint64_t len, uint64_t prot)
{
    void* p = mmap(reinterpret_cast<void*>(addr), len, prot_of(prot), MAP_SHARED | MAP_FIXED, g_ram_fd,
                   static_cast<off_t>(offset));
    return p == MAP_FAILED ? -errno : 0;
}

int64_t unmap(uint64_t addr, uint64_t len)
{
    void* p = mmap(reinterpret_cast<void*>(addr), len, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? -errno : 0;
}

int64_t protect(uint64_t addr, uint64_t len, uint64_t prot)
{
    return mprotect(reinterpret_cast<void*>(addr), len, prot_of(prot)) == 0 ? 0 : -errno;
}

bool map_file(uint8_t* at, int fd, uint64_t len, std::string* why)
{
    void* p = mmap(at, len, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0);
    if (p != at) return why && (*why = std::string("mapping the file: ") + std::strerror(errno), false);
    return true;
}

void prefault(uint64_t addr, uint64_t len)
{
#ifdef MADV_POPULATE_WRITE
    // writable pages without writing them; a read-only range only for
    // reading; a range without access is refused
    auto* p = reinterpret_cast<uint8_t*>(addr);
    if (madvise(p, len, MADV_POPULATE_WRITE) != 0) madvise(p, len, MADV_POPULATE_READ);
#else
    (void)addr;
    (void)len;
#endif
}

void set_thread_qos(VcpuQos) {}

int64_t discard(uint64_t, uint64_t offset, uint64_t len)
{
    return fallocate(g_ram_fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE, static_cast<off_t>(offset),
                     static_cast<off_t>(len)) == 0
               ? 0
               : -errno;
}

uint64_t monotonic_ns() { return now_ns(CLOCK_MONOTONIC); }
uint64_t continuous_ns() { return now_ns(CLOCK_BOOTTIME); }
uint64_t realtime_ns() { return now_ns(CLOCK_REALTIME); }

bool timer_start(void (*expired)(), std::string*)
{
    {
        std::lock_guard<std::mutex> lock(g_timer.lock);
        g_timer.expired = expired;
        g_timer.stop = false;  // a run before this one stopped it
        g_timer.deadline = 0;
        g_timer.period = 0;
    }
    g_timer.thread = van::runtime::start_host_thread(timer_loop);
    return true;
}

void timer_set(uint64_t deadline, uint64_t period)
{
    {
        std::lock_guard<std::mutex> lock(g_timer.lock);
        g_timer.deadline = deadline;
        g_timer.period = period;
    }
    g_timer.cv.notify_one();
}

void timer_stop()
{
    {
        std::lock_guard<std::mutex> lock(g_timer.lock);
        g_timer.stop = true;
    }
    g_timer.cv.notify_one();
    if (g_timer.thread.joinable()) g_timer.thread.join();
}

void wait_word(std::atomic<uint64_t>* word, uint64_t ns)
{
    // the low word holds every bit
    timespec ts{static_cast<time_t>(ns / 1000000000ull), static_cast<long>(ns % 1000000000ull)};
    syscall(SYS_futex, reinterpret_cast<uint32_t*>(word), FUTEX_WAIT_PRIVATE, 0, &ts, nullptr, 0);
}

void wake_word(std::atomic<uint64_t>* word)
{
    syscall(SYS_futex, reinterpret_cast<uint32_t*>(word), FUTEX_WAKE_PRIVATE, 1, nullptr, nullptr, 0);
}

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

char* make_stack(size_t size)
{
    void* p = mmap(nullptr, size + kGuard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                   -1, 0);
    if (p == MAP_FAILED) return nullptr;
    if (mprotect(p, kGuard, PROT_NONE) != 0) return nullptr;
    return static_cast<char*>(p) + kGuard + size;
}

namespace {

// A record of the signal frame's __reserved area (Linux arm64:
// fpsimd_context, esr_context, ...), or null
uint8_t* frame_record(const ucontext_t* uc, uint32_t want, uint32_t min_size)
{
    auto* p = const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(uc->uc_mcontext.__reserved));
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

}  // namespace

uint64_t fault_pc(const void* ucontext) { return static_cast<const ucontext_t*>(ucontext)->uc_mcontext.pc; }

void fault_read(const void* ucontext, const siginfo_t* si, van_bridge_fault& f)
{
    const auto* uc = static_cast<const ucontext_t*>(ucontext);
    const auto& mc = uc->uc_mcontext;
    f.pc = mc.pc;
    f.addr = reinterpret_cast<uint64_t>(si->si_addr);
    f.sp = mc.sp;
    std::memcpy(f.x, mc.regs, sizeof(f.x));
    if (const uint8_t* esr = frame_record(uc, kEsrMagic, 16)) std::memcpy(&f.esr, esr + 8, 8);
    if (const uint8_t* fp = frame_record(uc, kFpsimdMagic, kFpsimdSize)) {
        uint32_t fpsr = 0, fpcr = 0;
        std::memcpy(&fpsr, fp + 8, 4);
        std::memcpy(&fpcr, fp + 12, 4);
        f.fpsr = fpsr;
        f.fpcr = fpcr;
        std::memcpy(f.v, fp + 16, sizeof(f.v));
    }
}

void fault_write(void* ucontext, const van_bridge_fault& f)
{
    auto* uc = static_cast<ucontext_t*>(ucontext);
    auto& mc = uc->uc_mcontext;
    mc.pc = f.pc;
    mc.sp = f.sp;
    // every register but the platform register, which is the host's
    for (int i = 0; i < 31; i++)
        if (i != 18) mc.regs[i] = f.x[i];
    if (uint8_t* fp = frame_record(uc, kFpsimdMagic, kFpsimdSize)) std::memcpy(fp + 16, f.v, sizeof(f.v));
}

bool read_memory(uint64_t addr, void* out, size_t len)
{
    // the process's own memory: a fault becomes EFAULT
    iovec local{out, len}, remote{reinterpret_cast<void*>(addr), len};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(len);
}

void write_maps(int fd)
{
    const int maps = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (maps < 0) return;
    char buf[4096];
    for (;;) {
        const ssize_t n = ::read(maps, buf, sizeof(buf));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        for (ssize_t done = 0; done < n;) {
            const ssize_t w = ::write(fd, buf + done, static_cast<size_t>(n - done));
            if (w < 0 && errno == EINTR) continue;
            if (w <= 0) break;
            done += w;
        }
    }
    ::close(maps);
}

void thread_identity(uint64_t* id, char* name, size_t size)
{
    *id = static_cast<uint64_t>(syscall(SYS_gettid));
    char comm[17] = {};
    if (prctl(PR_GET_NAME, comm, 0, 0, 0) != 0) comm[0] = 0;
    size_t i = 0;
    for (; size && i + 1 < size && comm[i]; i++) name[i] = comm[i];
    if (size) name[i] = 0;
}

std::string self_executable() { return "/proc/self/exe"; }

}  // namespace van::runtime::kernel::platform
