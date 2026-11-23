// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0 (Darwin host): output, timing, VM helpers and the fault guard.
#include "m0.h"

#include <errno.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <TargetConditionals.h>
#include <mach/vm_map.h>

const char* m0_probe = "m0";
int m0_failures;

void m0_kv(const char* key, const char* fmt, ...)
{
    va_list ap;
    printf("m0.%s.%s=", m0_probe, key);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
}

int m0_check(const char* name, int ok)
{
    printf("m0.%s.check.%s=%s\n", m0_probe, name, ok ? "pass" : "FAIL");
    fflush(stdout);
    if (!ok)
        m0_failures++;
    return ok;
}

uint64_t m0_now_ns(void)
{
    return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

void m0_flush(void)
{
    fflush(stdout);
#if TARGET_OS_IPHONE
    usleep(300000); /* the tee thread (m0_main.c) copies to the log file */
#endif
}

int csops(pid_t pid, unsigned int ops, void* useraddr, size_t usersize);

void m0_csflags(const char* key)
{
    uint32_t f = 0;
    if (csops(getpid(), 0 /* CS_OPS_STATUS */, &f, sizeof(f)) == 0)
        m0_kv(key, "%#x (valid %d, get-task-allow %d, hard %d, kill %d, enforcement %d, runtime %d, debugged %d)",
              f, !!(f & 0x1), !!(f & 0x4), !!(f & 0x100), !!(f & 0x200), !!(f & 0x1000), !!(f & 0x10000),
              !!(f & 0x10000000));
    else
        m0_kv(key, "csops failed: %s", strerror(errno));
}

int m0_vm_info(struct m0_vm_info* out)
{
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    memset(&info, 0, sizeof(info));
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) != KERN_SUCCESS)
        return -1;
    out->footprint = info.phys_footprint;
    out->min_address = count >= TASK_VM_INFO_REV2_COUNT ? info.min_address : 0;
    out->max_address = count >= TASK_VM_INFO_REV2_COUNT ? info.max_address : 0;
    return 0;
}

const char* m0_kr(kern_return_t kr)
{
    return mach_error_string(kr);
}

kern_return_t m0_reserve(uint64_t* addr, uint64_t size, int fixed, uint64_t align_mask)
{
    vm_address_t a = (vm_address_t)*addr;
    int flags = fixed ? (VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE) : VM_FLAGS_ANYWHERE;
    kern_return_t kr = vm_map(mach_task_self(), &a, (vm_size_t)size, (vm_address_t)align_mask,
                                 flags, MEMORY_OBJECT_NULL, 0, FALSE, VM_PROT_NONE, VM_PROT_NONE,
                                 VM_INHERIT_NONE);
    if (kr == KERN_SUCCESS)
        *addr = a;
    return kr;
}

kern_return_t m0_unreserve_range(uint64_t addr, uint64_t size)
{
    return m0_reserve(&addr, size, 1, 0);
}

kern_return_t m0_alias(uint64_t dst, uint64_t src, uint64_t size, int copy, vm_prot_t* cur, vm_prot_t* max)
{
    vm_address_t a = (vm_address_t)dst;
    return vm_remap(mach_task_self(), &a, (vm_size_t)size, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE,
                    mach_task_self(), (vm_address_t)src, copy ? TRUE : FALSE, cur, max,
                    VM_INHERIT_NONE);
}

kern_return_t m0_map_entry(uint64_t* addr, uint64_t size, mach_port_t entry, uint64_t offset,
                           int fixed, vm_prot_t prot)
{
    vm_address_t a = (vm_address_t)*addr;
    int flags = fixed ? (VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE) : VM_FLAGS_ANYWHERE;
    kern_return_t kr = vm_map(mach_task_self(), &a, (vm_size_t)size, 0, flags, entry,
                                 (vm_offset_t)offset, FALSE, prot, prot, VM_INHERIT_NONE);
    if (kr == KERN_SUCCESS)
        *addr = a;
    return kr;
}

kern_return_t m0_make_entry(uint64_t size, mach_port_t* entry)
{
    memory_object_size_t s = size;
    kern_return_t kr = mach_make_memory_entry_64(mach_task_self(), &s, 0,
                                                 MAP_MEM_NAMED_CREATE | VM_PROT_READ | VM_PROT_WRITE,
                                                 entry, MACH_PORT_NULL);
    if (kr == KERN_SUCCESS && s < size)
        kr = KERN_NO_SPACE;
    return kr;
}

int m0_region(uint64_t addr, struct m0_region* out)
{
    vm_address_t a = (vm_address_t)addr;
    vm_size_t size = 0;
    natural_t depth = 0;
    for (;;) {
        vm_region_submap_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (vm_region_recurse_64(mach_task_self(), &a, &size, &depth, (vm_region_recurse_info_t)&info,
                                 &count) != KERN_SUCCESS)
            return -1;
        if (info.is_submap) {
            depth++;
            continue;
        }
        if (a > addr)
            return -1;
        out->start = a;
        out->size = size;
        out->prot = info.protection;
        out->max_prot = info.max_protection;
        out->share_mode = info.share_mode;
        out->object_id = info.object_id;
        out->ref_count = info.ref_count;
        out->pages_resident = info.pages_resident;
        out->user_tag = (int)info.user_tag;
        return 0;
    }
}

int m0_region_next(uint64_t addr, struct m0_region* out)
{
    vm_address_t a = (vm_address_t)addr;
    vm_size_t size = 0;
    natural_t depth = 0; /* top level: a submap (the shared region) is one region */
    vm_region_submap_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
    if (vm_region_recurse_64(mach_task_self(), &a, &size, &depth, (vm_region_recurse_info_t)&info, &count) !=
        KERN_SUCCESS)
        return -1;
    out->start = a;
    out->size = size;
    out->prot = info.protection;
    out->max_prot = info.max_protection;
    out->share_mode = info.share_mode;
    out->object_id = info.object_id;
    out->ref_count = info.ref_count;
    out->pages_resident = info.pages_resident;
    out->user_tag = info.is_submap ? -1 : (int)info.user_tag;
    return 0;
}

int m0_page_disposition(uint64_t addr)
{
    integer_t disp = 0, ref = 0;
    if (vm_map_page_query(mach_task_self(), (vm_offset_t)addr, &disp, &ref) != KERN_SUCCESS)
        return -1;
    return disp;
}

const char* m0_disposition_text(int d, char* buf, size_t n)
{
    if (d < 0) {
        snprintf(buf, n, "query failed");
        return buf;
    }
    snprintf(buf, n, "%#x%s%s%s%s%s", d, (d & VM_PAGE_QUERY_PAGE_PRESENT) ? " present" : "",
             (d & VM_PAGE_QUERY_PAGE_EXTERNAL) ? " external" : "",
             (d & VM_PAGE_QUERY_PAGE_CS_VALIDATED) ? " cs-validated" : "",
             (d & VM_PAGE_QUERY_PAGE_CS_TAINTED) ? " cs-tainted" : "",
             (d & VM_PAGE_QUERY_PAGE_CS_NX) ? " cs-nx" : "");
    return buf;
}

static sigjmp_buf* guard_jmp;
static volatile sig_atomic_t guard_signo;
static volatile uint64_t guard_addr;

static void guard_handler(int signo, siginfo_t* si, void* uc)
{
    (void)uc;
    guard_signo = signo;
    guard_addr = (uint64_t)(uintptr_t)si->si_addr;
    if (guard_jmp)
        siglongjmp(*guard_jmp, 1);
    signal(signo, SIG_DFL);
}

void m0_guard(void (*fn)(void*), void* arg, struct m0_fault* out)
{
    struct sigaction sa, old_segv, old_bus;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = guard_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, &old_segv);
    sigaction(SIGBUS, &sa, &old_bus);
    sigjmp_buf jb;
    memset(out, 0, sizeof(*out));
    guard_signo = 0;
    if (sigsetjmp(jb, 1) == 0) {
        guard_jmp = &jb;
        fn(arg);
    } else {
        out->faulted = 1;
        out->signo = guard_signo;
        out->addr = guard_addr;
    }
    guard_jmp = NULL;
    sigaction(SIGSEGV, &old_segv, NULL);
    sigaction(SIGBUS, &old_bus, NULL);
}
