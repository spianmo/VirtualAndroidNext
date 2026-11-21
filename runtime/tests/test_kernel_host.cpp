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
// first sample's innermost kernel frame is in the image's spin().
//
// On Linux it also checks that the platform's fault_write() leaves the
// frame's platform register as it was (a synthetic frame).
//
// pthread_create() is replaced here by one that stores the new thread's
// identity 300 ms after the thread started (Darwin's libpthread stores it
// only after the thread may already run): the vCPU's faults, from its
// first milliseconds on, must reach the image's hook all the same.
//
//   van-runtime-test-kernel-host <image> <host page size, 0: the system's> [stall]
#include <dlfcn.h>
#include <pthread.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "van/kernel_host.h"

#ifdef __linux__
#include <ucontext.h>

#include "kernel_host_platform.h"
#endif

#ifdef __GLIBC__
#define VAN_TEST_NOEXCEPT noexcept  // as glibc declares it for C++
#else
#define VAN_TEST_NOEXCEPT
#endif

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

int stall_test(van_kernel_host_options& o)
{
    o.cmdline = "mem=4M stall";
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

}  // namespace

int main(int argc, char** argv)
{
    if (argc != 3 && !(argc == 4 && std::strcmp(argv[3], "stall") == 0)) {
        std::fprintf(stderr, "usage: van-runtime-test-kernel-host <image> <host page> [stall]\n");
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
    o.stall_ms = argc == 4 ? 200 : 1000;
    if (argc == 4) return stall_test(o);
#ifdef __linux__
    if (!platform_register_kept()) {
        std::fprintf(stderr, "FAIL: fault_write() changed the frame's platform register\n");
        return 1;
    }
#endif
    const uint64_t page = o.host_page_size ? o.host_page_size : static_cast<uint64_t>(sysconf(_SC_PAGESIZE));
    // 4 KiB requests succeed only on a host whose pages are 4 KiB
    const int64_t want = kAlways | (page <= 4096 ? kFineGrained : 0);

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
