// SPDX-License-Identifier: GPL-2.0-or-later
//
// The platform half of the freestanding kernel's host (van/kernel_host.h).
// kernel_host.cpp holds what every host shares: the bridge table, its
// checks and counts, the engine, the device runtime, the vCPU thread and
// the fault handler. This interface is what differs, implemented by
// kernel_host_linux.cpp and kernel_host_darwin.cpp: the image's bytes and
// the mapping of its read-only part, the window, RAM, the clocks and the
// timer, the vCPU's wait, entropy, stacks, the signal frame of a
// synchronous fault and reads that cannot fault.
//
// Errors are negative Linux errno values (the bridge's) on every host.
#pragma once

#include <signal.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "van/kernel_bridge.h"
#include "vcpu_qos.h"

namespace van::runtime::kernel::platform {

// The Linux errno values the bridge uses
inline constexpr int64_t kEPERM = 1, kENOENT = 2, kEIO = 5, kENOMEM = 12, kEACCES = 13, kEFAULT = 14,
                         kEBUSY = 16, kEEXIST = 17, kEINVAL = 22, kENOSPC = 28, kENOSYS = 38, kEPROTO = 71;

// The host's errno as the Linux value the bridge returns (kEIO for one it
// does not know)
int64_t linux_errno(int host_errno);

// The system's page size (16 KiB on Apple hosts)
uint64_t system_page();
// The host's cores, of every kind: Darwin its physical cores
// (hw.physicalcpu: performance and efficiency cores), Linux its online
// CPUs; at least 1
unsigned host_cores();

// The vCPUs a launcher offers by default on a host with `cores` cores
// (van_kernel_host_default_vcpus()): 4 where it has at least 4, else 1 (the
// counts the boot tests cover). A vCPU's carrier thread runs on any core,
// so an iPhone's 2 performance and 4 efficiency cores carry 4 vCPUs.
constexpr uint64_t default_vcpus(unsigned cores) { return cores >= 4 ? 4 : 1; }

// The image: the bytes parse_image() reads and place_writable() copies,
// and what the read-only part is mapped from (Linux: the image file;
// Darwin: the signed Mach-O section of a kernel package)
struct ImageData {
    const uint8_t* data = nullptr;
    size_t size = 0;
    std::vector<uint8_t> owned;  // the bytes when the platform read them
    std::string path;
};

// Opens the image at path; false with the reason
bool open_image(const char* path, ImageData& out, std::string* why);

// Reserves size bytes without access, aligned to align (a power of two of
// at least the host page), searched from lo up and inside [lo, hi); never
// released while the process lives. nullptr with the reason.
uint8_t* reserve_window(uint64_t size, uint64_t align, uint64_t lo, uint64_t hi, std::string* why);

// The window's place (van/kernel_bridge.h: the kernel's user address space
// ends at the window, at 2^39 at most): from 1 TiB up, inside [2^39, 2^48),
// where userspace keeps the whole 39-bit space; where the host's address
// space has no room there (an iPhone's ends at 2^39), or with low (the
// launchers' --low-window), from 2^38 up, 1 GiB aligned, inside [2^38,
// 2^48), the user address space ending at the window's base.
inline constexpr uint64_t kWindowHint = 1ull << 40;
inline constexpr uint64_t kWindowTop = 1ull << 48;
inline uint8_t* place_window(uint64_t size, uint64_t page, bool low, std::string* why)
{
    std::string high_why;
    if (!low)
        if (uint8_t* p = reserve_window(size, page, kWindowHint, kWindowTop, &high_why)) return p;
    const uint64_t align = page > VAN_BRIDGE_USER_TOP_ALIGN ? page : VAN_BRIDGE_USER_TOP_ALIGN;
    uint8_t* p = reserve_window(size, align, VAN_BRIDGE_USER_TOP_MIN, kWindowTop, why);
    if (!p && why && !high_why.empty()) *why = "from 1 TiB: " + high_why + "; from 2^38: " + *why;
    return p;
}

// The end of the kernel's user address space for a window at base
inline constexpr uint64_t user_top(uint64_t base)
{
    const uint64_t top = base & ~(VAN_BRIDGE_USER_TOP_ALIGN - 1);
    return top < VAN_BRIDGE_USER_TOP_MAX ? top : VAN_BRIDGE_USER_TOP_MAX;
}

// Maps the image's [0, len) at base, read-only and executable, never
// writable later; a window reused for the same image keeps the text the
// last call mapped there (Darwin: iOS refuses to replace an executable
// mapping, KERN_PROTECTION_FAILURE)
bool map_text(const ImageData& image, uint8_t* base, uint64_t len, std::string* why);

// Maps [0, len) of the open file fd at at, read-only, shared and never
// executable, replacing the reservation there (a read-only disk's host
// window)
bool map_file(uint8_t* at, int fd, uint64_t len, std::string* why);

// Faults [addr, addr + len) of RAM's linear mapping in without changing
// it, skipping what its protection does not allow (the working set's
// read-ahead; never the vCPU)
void prefault(uint64_t addr, uint64_t len);

// The calling thread's scheduling class (Darwin: its QoS class; Linux:
// nothing)
void set_thread_qos(VcpuQos qos);

// RAM: one memory object of size bytes, mapped read-write at at (its
// linear mapping), reading as zero
bool create_ram(uint8_t* at, uint64_t size, std::string* why);
// The memory object of create_ram() freed with its pages, resident or
// compressed, once no view maps it: its linear mapping [at, at + size)
// reserved again (every other view must be gone)
void release_ram(uint8_t* at, uint64_t size);

// The window calls, after the common checks (whole host pages, ranges):
// RAM [offset, offset + len) at addr with prot (VAN_BRIDGE_PROT_READ,
// _WRITE), replacing what was there
int64_t map_ram(uint64_t addr, uint64_t offset, uint64_t len, uint64_t prot);
// [addr, addr + len) back to reserved without access
int64_t unmap(uint64_t addr, uint64_t len);
int64_t protect(uint64_t addr, uint64_t len, uint64_t prot);
// RAM [offset, offset + len), whose linear mapping is at addr, reads as
// zero afterwards in every view, whatever their protection, and the host
// may drop its pages
int64_t discard(uint64_t addr, uint64_t offset, uint64_t len);

// Clocks (ns): monotonic (not counting system sleep), continuous (the
// same clock counting system sleep: it is ahead of monotonic by the
// system's sleep since its boot) and real time
uint64_t monotonic_ns();
uint64_t continuous_ns();
uint64_t realtime_ns();

// The timer: a host thread of its own (start_host_thread()) calls expired()
// at each deadline (monotonic ns), without the timer's lock (expired() may
// call timer_set()); a period re-arms it, deadline 0 disarms it.
// timer_set() may run on any thread.
bool timer_start(void (*expired)(), std::string* why);
void timer_set(uint64_t deadline, uint64_t period);
void timer_stop();

// The vCPU's idle wait: returns once *word is nonzero (at once if it is),
// after wake_word(), or after ns; spurious returns are allowed
void wait_word(std::atomic<uint64_t>* word, uint64_t ns);
void wake_word(std::atomic<uint64_t>* word);

// Fills buf: len, or -errno
int64_t random_bytes(void* buf, uint64_t len);

// A stack of size bytes with a guard page below it; returns its top
char* make_stack(size_t size);

// The signal frame of a synchronous fault (the handler's third argument)
uint64_t fault_pc(const void* ucontext);
// The interrupted registers, the fault address and the ESR
void fault_read(const void* ucontext, const siginfo_t* si, van_bridge_fault& f);
// Resume with f's pc, sp, general registers (the platform register stays
// the host's) and V registers
void fault_write(void* ucontext, const van_bridge_fault& f);

// Copies len bytes at addr of this process to out without faulting:
// false when any of them is not readable (the stall watchdog's walk of
// the vCPU's frame chain)
bool read_memory(uint64_t addr, void* out, size_t len);

// Writes what a fatal fault's report needs to map its addresses to code
// to fd (async-signal-safe): Linux, /proc/self/maps; Darwin, nothing
void write_maps(int fd);

// The calling thread's system id and name, for a fatal fault's report
// (async-signal-safe; the name may be empty)
void thread_identity(uint64_t* id, char* name, size_t size);

// The running executable's path (the launcher executes itself again on a
// guest reboot)
std::string self_executable();

}  // namespace van::runtime::kernel::platform
