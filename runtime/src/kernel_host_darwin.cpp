// SPDX-License-Identifier: GPL-2.0-or-later
//
// The freestanding kernel's host on Darwin (kernel_host_platform.h;
// docs/architecture.md, Darwin host).
//
// - Image: a kernel package, a Mach-O image (dylib) whose 16 KiB-aligned
//   section __TEXT,__van_kernel holds the kernel ELF, signed with it
//   (runtime/README.md, Kernel packages). The read-only part is an alias of
//   the section (vm_remap without copy: no new executable memory, the
//   pages keep their code-signing validation), with current and maximum
//   protection r-x; the writable segments are copied into RAM.
// - Window: one vm_map reservation without access from 1 TiB up
//   (VM_FLAGS_ANYWHERE takes the address as where its search starts),
//   never released. Mappings replace parts of it (VM_FLAGS_FIXED |
//   VM_FLAGS_OVERWRITE); an unmapped part is reserved again. Every
//   reservation carries VAN_KERNEL_HOST_DARWIN_VM_TAG (van/kernel_host.h).
// - RAM: one named memory entry (MAP_MEM_NAMED_CREATE) from the image's
//   first writable page; the linear mapping and every kernel view map it,
//   and so does a read-write view of the host's own outside the window.
//   Discard is MADV_ZERO on the host's view (zero in every view without
//   faulting pages in, whatever the kernel's views allow: MADV_ZERO
//   refuses a range that is not writable) and MADV_FREE_REUSABLE on the
//   linear mapping (the footprint no longer counts them; page by page
//   where part of it is read-only, which it refuses). At the end of a run
//   the views and the entry go, and with the object its compressed pages,
//   which neither of the two drops.
// - Clocks: mach absolute time (uptime; stops in system sleep, as Linux's
//   CLOCK_MONOTONIC) in ns, and mach continuous time (counts the sleep,
//   as CLOCK_BOOTTIME); the timer is a kqueue thread with an absolute
//   EVFILT_TIMER on that clock (NOTE_CRITICAL: no coalescing); the idle
//   wait is os_sync_wait_on_address on the pending word.
// - Faults: the signal frame's exception state (FAR, ESR), thread state
//   and NEON state.
#include "kernel_host_platform.h"

#include <dlfcn.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/loader.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/vm_map.h>
#include <mach/vm_statistics.h>
#include <os/os_sync_wait_on_address.h>
#include <pthread.h>
#include <sys/event.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "van/kernel_host.h"
#include "van/kernel_package.h"
#include "van/runtime/runtime.h"

#if __DARWIN_OPAQUE_ARM_THREAD_STATE64
#error "the fault frame code reads the plain arm64 thread state (not arm64e)"
#endif

namespace van::runtime::kernel::platform {
namespace {

constexpr size_t kGuard = 64u << 10;
mach_port_t g_ram_entry = MACH_PORT_NULL;
// RAM read-write, outside the window: the view discard() zeroes through
uint8_t* g_ram_host = nullptr;

vm_prot_t vm_prot_of(uint64_t prot)
{
    return ((prot & VAN_BRIDGE_PROT_READ) ? VM_PROT_READ : 0) | ((prot & VAN_BRIDGE_PROT_WRITE) ? VM_PROT_WRITE : 0);
}

int64_t kr_errno(kern_return_t kr)
{
    switch (kr) {
    case KERN_SUCCESS: return 0;
    case KERN_INVALID_ARGUMENT: return -kEINVAL;
    case KERN_INVALID_ADDRESS: return -kEFAULT;
    case KERN_PROTECTION_FAILURE: return -kEACCES;
    case KERN_NO_SPACE:
    case KERN_RESOURCE_SHORTAGE: return -kENOMEM;
    default: return -kEIO;
    }
}

// The tag of the host's reservations (van/kernel_host.h)
static_assert(VAN_KERNEL_HOST_DARWIN_VM_TAG == VM_MEMORY_APPLICATION_SPECIFIC_1);
constexpr int kReservedTag = VM_MAKE_TAG(VAN_KERNEL_HOST_DARWIN_VM_TAG);

kern_return_t reserve(uint64_t addr, uint64_t len)
{
    vm_address_t a = static_cast<vm_address_t>(addr);
    return vm_map(mach_task_self(), &a, static_cast<vm_size_t>(len), 0,
                  VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE | kReservedTag, MEMORY_OBJECT_NULL, 0, FALSE, VM_PROT_NONE,
                  VM_PROT_NONE, VM_INHERIT_NONE);
}

// mach absolute time and ns
mach_timebase_info_data_t timebase()
{
    static const mach_timebase_info_data_t tb = [] {
        mach_timebase_info_data_t t{};
        mach_timebase_info(&t);
        return t;
    }();
    return tb;
}

uint64_t ticks_to_ns(uint64_t t)
{
    const auto tb = timebase();
    return static_cast<uint64_t>(static_cast<unsigned __int128>(t) * tb.numer / tb.denom);
}

uint64_t ns_to_ticks(uint64_t ns)
{
    const auto tb = timebase();
    return static_cast<uint64_t>(static_cast<unsigned __int128>(ns) * tb.denom / tb.numer);
}

// The timer: a kqueue with one absolute EVFILT_TIMER (ident 1) on mach
// absolute time, and an EVFILT_USER (ident 2) that stops the thread
struct Timer {
    std::mutex lock;
    int kq = -1;
    uint64_t deadline = 0;  // ns
    uint64_t period = 0;
    bool stop = false;
    void (*expired)() = nullptr;
    std::thread thread;
};

Timer g_timer;
constexpr uint64_t kTimerIdent = 1, kStopIdent = 2;

// Arms the kqueue timer at g_timer.deadline (0: removes it); lock held
void arm_locked()
{
    struct kevent64_s ev{};
    if (g_timer.deadline) {
        EV_SET64(&ev, kTimerIdent, EVFILT_TIMER, EV_ADD | EV_ONESHOT, NOTE_ABSOLUTE | NOTE_MACHTIME | NOTE_CRITICAL,
                 static_cast<int64_t>(ns_to_ticks(g_timer.deadline)), 0, 0, 0);
    } else {
        EV_SET64(&ev, kTimerIdent, EVFILT_TIMER, EV_DELETE, 0, 0, 0, 0, 0);
    }
    // a timer that is not armed cannot be deleted (ENOENT): nothing to do
    kevent64(g_timer.kq, &ev, 1, nullptr, 0, 0, nullptr);
}

void timer_loop()
{
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    for (;;) {
        struct kevent64_s ev{};
        const int n = kevent64(g_timer.kq, nullptr, 0, &ev, 1, 0, nullptr);
        if (n < 0 && errno == EINTR) continue;
        bool fire = false;
        {
            std::lock_guard<std::mutex> lock(g_timer.lock);
            if (g_timer.stop) return;
            if (n <= 0 || ev.filter != EVFILT_TIMER) continue;
            // the event may be of a deadline timer_set() replaced since
            const uint64_t now = monotonic_ns();
            if (g_timer.deadline && now >= g_timer.deadline) {
                fire = true;
                if (g_timer.period) {
                    g_timer.deadline += g_timer.period;
                    if (g_timer.deadline <= now) g_timer.deadline = now + g_timer.period;
                } else {
                    g_timer.deadline = 0;
                }
            }
            if (g_timer.deadline) arm_locked();
        }
        if (fire) g_timer.expired();
    }
}

// The kernel package of a Mach-O image: its mach header and the section
const uint8_t* package_section(const mach_header_64* mh, unsigned long* size)
{
    return getsectiondata(mh, VAN_KERNEL_PACKAGE_SEGMENT, VAN_KERNEL_PACKAGE_SECTION, size);
}

}  // namespace

int64_t linux_errno(int e)
{
    switch (e) {
    case EPERM: return kEPERM;
    case ENOENT: return kENOENT;
    case EIO: return kEIO;
    case ENOMEM: return kENOMEM;
    case EACCES: return kEACCES;
    case EFAULT: return kEFAULT;
    case EBUSY: return kEBUSY;
    case EEXIST: return kEEXIST;
    case EINVAL: return kEINVAL;
    case ENOSPC: return kENOSPC;
    case ENOSYS: return kENOSYS;
    case EPROTO: return kEPROTO;
    default: return kEIO;
    }
}

uint64_t system_page() { return static_cast<uint64_t>(vm_page_size); }

unsigned host_cores()
{
    int n = 0;
    size_t len = sizeof(n);
    if (sysctlbyname("hw.physicalcpu", &n, &len, nullptr, 0) == 0 && len == sizeof(n) && n > 0)
        return static_cast<unsigned>(n);
    return 1;
}

bool open_image(const char* path, ImageData& out, std::string* why)
{
    // a kernel package: loaded once, never unloaded (the window aliases it)
    void* h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!h) return why && (*why = std::string("loading the kernel package: ") + dlerror(), false);
    void* anchor = dlsym(h, VAN_KERNEL_PACKAGE_ANCHOR);
    Dl_info info{};
    if (!anchor || !dladdr(anchor, &info) || !info.dli_fbase)
        return why && (*why = std::string(path) + ": not a kernel package (no " VAN_KERNEL_PACKAGE_ANCHOR ")", false);
    unsigned long size = 0;
    const uint8_t* data = package_section(static_cast<const mach_header_64*>(info.dli_fbase), &size);
    if (!data || !size)
        return why && (*why = std::string(path) + ": no section " VAN_KERNEL_PACKAGE_SEGMENT
                                                  "," VAN_KERNEL_PACKAGE_SECTION,
                       false);
    if (reinterpret_cast<uintptr_t>(data) % vm_page_size)
        return why && (*why = std::string(path) + ": the kernel section is not host-page aligned", false);
    out.data = data;
    out.size = size;
    out.path = path;
    return true;
}

uint8_t* reserve_window(uint64_t size, uint64_t align, uint64_t lo, uint64_t hi, std::string* why)
{
    // VM_FLAGS_ANYWHERE searches from the address it is given
    vm_address_t a = static_cast<vm_address_t>(lo);
    const kern_return_t kr = vm_map(mach_task_self(), &a, static_cast<vm_size_t>(size),
                                    static_cast<vm_address_t>(align - 1), VM_FLAGS_ANYWHERE | kReservedTag,
                                    MEMORY_OBJECT_NULL, 0, FALSE, VM_PROT_NONE, VM_PROT_NONE, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS) {
        if (why) *why = mach_error_string(kr);
        return nullptr;
    }
    if (a < lo || a + size > hi) {
        vm_deallocate(mach_task_self(), a, static_cast<vm_size_t>(size));
        if (why) {
            char text[96];
            std::snprintf(text, sizeof(text), "no room for the window from 0x%llx to 0x%llx",
                          static_cast<unsigned long long>(lo), static_cast<unsigned long long>(hi));
            *why = text;
        }
        return nullptr;
    }
    return reinterpret_cast<uint8_t*>(a);
}

bool map_text(const ImageData& image, uint8_t* base, uint64_t len, std::string* why)
{
    if (len > image.size) return why && (*why = "the text runs past the kernel section", false);
    // the alias of the last call, which nothing unmaps (a package is never
    // unloaded, the host never maps over the text): kept for the same
    // section, base and length, as iOS refuses to overwrite it
    static const uint8_t* last_src = nullptr;
    static uint8_t* last_dst = nullptr;
    static uint64_t last_len = 0;
    if (last_src == image.data && last_dst == base && last_len == len) return true;
    vm_address_t dst = reinterpret_cast<vm_address_t>(base);
    vm_prot_t cur = 0, max = 0;
    kern_return_t kr = vm_remap(mach_task_self(), &dst, static_cast<vm_size_t>(len), 0,
                                VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                                reinterpret_cast<vm_address_t>(image.data), FALSE, &cur, &max, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS)
        return why && (*why = std::string("aliasing the text: ") + mach_error_string(kr), false);
    const vm_prot_t want = VM_PROT_READ | VM_PROT_EXECUTE;
    if ((max & want) != want) return why && (*why = "the kernel section cannot be executed", false);
    // exactly r-x, and never writable later (a dylib's __TEXT arrives with
    // maximum rwx)
    kr = vm_protect(mach_task_self(), dst, static_cast<vm_size_t>(len), TRUE, want);
    if (kr == KERN_SUCCESS) kr = vm_protect(mach_task_self(), dst, static_cast<vm_size_t>(len), FALSE, want);
    if (kr != KERN_SUCCESS)
        return why && (*why = std::string("protecting the text: ") + mach_error_string(kr), false);
    last_src = image.data;
    last_dst = base;
    last_len = len;
    return true;
}

bool create_ram(uint8_t* at, uint64_t size, std::string* why)
{
    memory_object_size_t s = size;
    kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &s, 0,
                                                 MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE, &g_ram_entry,
                                                 MACH_PORT_NULL);
    if (kr == KERN_SUCCESS && s < size) kr = KERN_NO_SPACE;
    if (kr != KERN_SUCCESS) return why && (*why = std::string("RAM: ") + mach_error_string(kr), false);
    if (map_ram(reinterpret_cast<uint64_t>(at), 0, size, VAN_BRIDGE_PROT_READ | VAN_BRIDGE_PROT_WRITE) != 0)
        return why && (*why = "mapping RAM failed", false);
    vm_address_t host = 0;
    kr = vm_map(mach_task_self(), &host, static_cast<vm_size_t>(size), 0, VM_FLAGS_ANYWHERE, g_ram_entry, 0, FALSE,
                VM_PROT_READ | VM_PROT_WRITE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
    if (kr != KERN_SUCCESS) return why && (*why = std::string("RAM's host view: ") + mach_error_string(kr), false);
    g_ram_host = reinterpret_cast<uint8_t*>(host);
    return true;
}

void release_ram(uint8_t* at, uint64_t size)
{
    // the linear mapping, the host's view and the entry's right: the last
    // references of the object
    reserve(reinterpret_cast<uint64_t>(at), size);
    if (g_ram_host) vm_deallocate(mach_task_self(), reinterpret_cast<vm_address_t>(g_ram_host), size);
    g_ram_host = nullptr;
    if (g_ram_entry != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), g_ram_entry);
    g_ram_entry = MACH_PORT_NULL;
}

int64_t map_ram(uint64_t addr, uint64_t offset, uint64_t len, uint64_t prot)
{
    vm_address_t a = static_cast<vm_address_t>(addr);
    // maximum read-write, so that a later protection may raise it again
    return kr_errno(vm_map(mach_task_self(), &a, static_cast<vm_size_t>(len), 0,
                           VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, g_ram_entry, static_cast<memory_object_offset_t>(offset),
                           FALSE, vm_prot_of(prot), VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE));
}

int64_t unmap(uint64_t addr, uint64_t len) { return kr_errno(reserve(addr, len)); }

int64_t protect(uint64_t addr, uint64_t len, uint64_t prot)
{
    return kr_errno(vm_protect(mach_task_self(), static_cast<vm_address_t>(addr), static_cast<vm_size_t>(len),
                               FALSE, vm_prot_of(prot)));
}

bool map_file(uint8_t* at, int fd, uint64_t len, std::string* why)
{
    void* p = mmap(at, len, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0);
    if (p != at) return why && (*why = std::string("mapping the file: ") + std::strerror(errno), false);
    // as the window: not inherited
    minherit(at, len, VM_INHERIT_NONE);
    return true;
}

void prefault(uint64_t addr, uint64_t len)
{
    // Wiring faults the pages in with the mapping's protection (writable
    // pages are made writable, nothing is copied: the entry stays shared),
    // and unwiring leaves them in place; a chunk the protection does not
    // allow is refused and skipped. Reading through another view would
    // count the pages in the footprint a second time.
    constexpr uint64_t kChunk = 1ull << 20;
    for (uint64_t off = 0; off < len; off += kChunk) {
        void* p = reinterpret_cast<void*>(addr + off);
        const size_t n = static_cast<size_t>(std::min(kChunk, len - off));
        if (mlock(p, n) == 0) munlock(p, n);
    }
}

void set_thread_qos(VcpuQos qos)
{
    qos_class_t c = QOS_CLASS_DEFAULT;
    switch (qos) {
    case VcpuQos::UserInteractive: c = QOS_CLASS_USER_INTERACTIVE; break;
    case VcpuQos::UserInitiated: c = QOS_CLASS_USER_INITIATED; break;
    case VcpuQos::Default: c = QOS_CLASS_DEFAULT; break;
    case VcpuQos::Utility: c = QOS_CLASS_UTILITY; break;
    case VcpuQos::Background: c = QOS_CLASS_BACKGROUND; break;
    }
    pthread_set_qos_class_self_np(c, 0);
}

int64_t discard(uint64_t addr, uint64_t offset, uint64_t len)
{
    // zero in every view, through the host's own writable one
    if (madvise(g_ram_host + offset, len, MADV_ZERO) != 0) return -linux_errno(errno);
    // the zeroed pages leave the footprint (their contents stay zero
    // whether the system takes them or not): refused for a range with a
    // read-only page, so then page by page, the read-only ones staying
    auto* p = reinterpret_cast<uint8_t*>(addr);
    if (madvise(p, len, MADV_FREE_REUSABLE) != 0)
        for (uint64_t off = 0; off < len; off += vm_page_size) madvise(p + off, vm_page_size, MADV_FREE_REUSABLE);
    return 0;
}

uint64_t monotonic_ns() { return ticks_to_ns(mach_absolute_time()); }
uint64_t continuous_ns() { return ticks_to_ns(mach_continuous_time()); }
uint64_t realtime_ns() { return clock_gettime_nsec_np(CLOCK_REALTIME); }

bool timer_start(void (*expired)(), std::string* why)
{
    {
        std::lock_guard<std::mutex> lock(g_timer.lock);
        g_timer.expired = expired;
        g_timer.stop = false;  // a run before this one stopped it
        g_timer.deadline = 0;
        g_timer.period = 0;
    }
    if (g_timer.kq >= 0) close(g_timer.kq);
    g_timer.kq = kqueue();
    if (g_timer.kq < 0) return why && (*why = std::string("kqueue: ") + std::strerror(errno), false);
    struct kevent64_s ev{};
    EV_SET64(&ev, kStopIdent, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, 0, 0, 0);
    if (kevent64(g_timer.kq, &ev, 1, nullptr, 0, 0, nullptr) != 0)
        return why && (*why = std::string("kevent: ") + std::strerror(errno), false);
    g_timer.thread = van::runtime::start_host_thread(timer_loop);
    return true;
}

void timer_set(uint64_t deadline, uint64_t period)
{
    std::lock_guard<std::mutex> lock(g_timer.lock);
    g_timer.deadline = deadline;
    g_timer.period = period;
    arm_locked();
}

void timer_stop()
{
    if (g_timer.kq < 0) return;
    {
        std::lock_guard<std::mutex> lock(g_timer.lock);
        g_timer.stop = true;
    }
    struct kevent64_s ev{};
    EV_SET64(&ev, kStopIdent, EVFILT_USER, 0, NOTE_TRIGGER, 0, 0, 0, 0);
    kevent64(g_timer.kq, &ev, 1, nullptr, 0, 0, nullptr);
    if (g_timer.thread.joinable()) g_timer.thread.join();
}

void wait_word(std::atomic<uint64_t>* word, uint64_t ns)
{
    os_sync_wait_on_address_with_timeout(word, 0, sizeof(uint64_t), OS_SYNC_WAIT_ON_ADDRESS_NONE,
                                         OS_CLOCK_MACH_ABSOLUTE_TIME, ns ? ns : 1);
}

void wake_word(std::atomic<uint64_t>* word)
{
    os_sync_wake_by_address_any(word, sizeof(uint64_t), OS_SYNC_WAKE_BY_ADDRESS_NONE);
}

int64_t random_bytes(void* buf, uint64_t len)
{
    arc4random_buf(buf, len);
    return static_cast<int64_t>(len);
}

char* make_stack(size_t size)
{
    void* p = mmap(nullptr, size + kGuard, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) return nullptr;
    if (mprotect(p, kGuard, PROT_NONE) != 0) return nullptr;
    return static_cast<char*>(p) + kGuard + size;
}

uint64_t fault_pc(const void* ucontext) { return static_cast<const ucontext_t*>(ucontext)->uc_mcontext->__ss.__pc; }

void fault_read(const void* ucontext, const siginfo_t*, van_bridge_fault& f)
{
    const auto* mc = static_cast<const ucontext_t*>(ucontext)->uc_mcontext;
    f.pc = mc->__ss.__pc;
    f.addr = mc->__es.__far;
    f.esr = mc->__es.__esr;
    f.sp = mc->__ss.__sp;
    for (int i = 0; i < 29; i++) f.x[i] = mc->__ss.__x[i];
    f.x[29] = mc->__ss.__fp;
    f.x[30] = mc->__ss.__lr;
    static_assert(sizeof(mc->__ns.__v) == sizeof(f.v));
    std::memcpy(f.v, mc->__ns.__v, sizeof(f.v));
    f.fpsr = mc->__ns.__fpsr;
    f.fpcr = mc->__ns.__fpcr;
}

void fault_write(void* ucontext, const van_bridge_fault& f)
{
    auto* mc = static_cast<ucontext_t*>(ucontext)->uc_mcontext;
    mc->__ss.__pc = f.pc;
    mc->__ss.__sp = f.sp;
    // every register but the platform register, which is the host's
    for (int i = 0; i < 29; i++)
        if (i != 18) mc->__ss.__x[i] = f.x[i];
    mc->__ss.__fp = f.x[29];
    mc->__ss.__lr = f.x[30];
    std::memcpy(mc->__ns.__v, f.v, sizeof(f.v));
}

bool read_memory(uint64_t addr, void* out, size_t len)
{
    vm_size_t got = 0;
    return vm_read_overwrite(mach_task_self(), static_cast<vm_address_t>(addr), static_cast<vm_size_t>(len),
                             reinterpret_cast<vm_address_t>(out), &got) == KERN_SUCCESS &&
           got == len;
}

void write_maps(int) {}

void thread_identity(uint64_t* id, char* name, size_t size)
{
    *id = 0;
    pthread_threadid_np(nullptr, id);
    if (size && pthread_getname_np(pthread_self(), name, size) != 0) name[0] = 0;
}

std::string self_executable()
{
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::string path(size, '\0');
    if (_NSGetExecutablePath(path.data(), &size) != 0) return {};
    path.resize(std::strlen(path.c_str()));
    char real[PATH_MAX];
    return realpath(path.c_str(), real) ? std::string(real) : path;
}

}  // namespace van::runtime::kernel::platform
