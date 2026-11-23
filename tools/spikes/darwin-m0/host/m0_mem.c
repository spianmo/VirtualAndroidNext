// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, probe `mem`: how much guest RAM (named memory entries, each
// mapped once or twice) the process can commit before the system ends it
// (jetsam on iOS).
//
//   m0 mem [--views 1|2] [--step-mib N] [--chunk-mib N] [--max-mib N] [--log <path>]
//
// Makes entries of --chunk-mib (default 1024) until --max-mib (default
// 32768), maps each where the system has room (and a second, read-only view
// with --views 2), writes one byte per 4 KiB through the first view,
// --step-mib at a time, and then reads the same range through the second
// (on Darwin every view that touched a page is charged for it). After each step
// it prints, and writes with fsync to --log (the process may be killed at
// any step), the committed size, phys_footprint, os_proc_available_memory()
// and the task's footprint limit (TASK_VM_INFO limit_bytes_remaining) where
// the system reports them. Ends at --max-mib or when the limit is reached
// (the last written line is then the answer).
#include "m0.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <TargetConditionals.h>
#include <mach/vm_map.h>
#if TARGET_OS_IPHONE
#include <os/proc.h>
#endif

#define MIB (1ull << 20)

static int log_fd = -1;

static void line(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void line(const char* fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n > sizeof(buf) - 2)
        n = (int)sizeof(buf) - 2;
    buf[n++] = '\n';
    fwrite(buf, 1, (size_t)n, stdout);
    fflush(stdout);
    if (log_fd >= 0 && write(log_fd, buf, (size_t)n) == n)
        fsync(log_fd);
}

struct mem_info {
    uint64_t footprint, peak, limit_remaining, available;
    int have_limit, have_available;
};

static void mem_info(struct mem_info* m)
{
    memset(m, 0, sizeof(*m));
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    memset(&info, 0, sizeof(info));
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) == KERN_SUCCESS) {
        m->footprint = info.phys_footprint;
        if (count >= TASK_VM_INFO_REV2_COUNT)
            m->peak = info.ledger_phys_footprint_peak;
        if (count >= TASK_VM_INFO_REV4_COUNT) {
            m->limit_remaining = info.limit_bytes_remaining;
            m->have_limit = 1;
        }
    }
#if TARGET_OS_IPHONE
    m->available = os_proc_available_memory();
    m->have_available = 1;
#endif
}

int m0_probe_mem(int argc, char** argv)
{
    uint64_t views = 1, step_mib = 64, max_mib = 32768, chunk_mib = 1024;
    const char* log_path = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--views") && i + 1 < argc)
            views = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--step-mib") && i + 1 < argc)
            step_mib = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--max-mib") && i + 1 < argc)
            max_mib = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--chunk-mib") && i + 1 < argc)
            chunk_mib = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--log") && i + 1 < argc)
            log_path = argv[++i];
        else {
            fprintf(stderr, "mem: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    if ((views != 1 && views != 2) || step_mib == 0 || max_mib < step_mib || chunk_mib < step_mib ||
        chunk_mib % step_mib) {
        fprintf(stderr, "mem: --views 1|2, --step-mib > 0, --max-mib and --chunk-mib multiples of it\n");
        return 2;
    }
    m0_probe = "mem";
    if (log_path) {
        log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (log_fd < 0)
            fprintf(stderr, "mem: cannot open %s: %s\n", log_path, strerror(errno));
    }
    struct mem_info m;
    mem_info(&m);
    line("m0.mem.views=%llu", (unsigned long long)views);
    /* limit_remaining: TASK_VM_INFO limit_bytes_remaining (0: no limit
       reported); available: os_proc_available_memory() (iOS only) */
    line("m0.mem.start=footprint %llu MiB, limit_remaining %s%llu MiB, available %s%llu MiB",
         (unsigned long long)(m.footprint / MIB), m.have_limit ? "" : "(n/a) ",
         (unsigned long long)(m.limit_remaining / MIB), m.have_available ? "" : "(n/a) ",
         (unsigned long long)(m.available / MIB));

    /* RAM in entries of --chunk-mib, each with its views (one large entry
       is limited by the largest free range of the address space, small on
       iOS without extended virtual addressing) */
    uint64_t chunk = chunk_mib * MIB, total = max_mib * MIB, done = 0, t0 = m0_now_ns();
    uint64_t nchunks = (total + chunk - 1) / chunk;
    uint64_t* views_a = calloc(nchunks, sizeof(uint64_t));
    uint64_t* views_b = calloc(nchunks, sizeof(uint64_t));
    mach_port_t* entries = calloc(nchunks, sizeof(mach_port_t));
    uint64_t made = 0;
    const char* why = "the requested size was reached";
    while (done < total) {
        uint64_t size = total - done < chunk ? total - done : chunk;
        mach_port_t e = MACH_PORT_NULL;
        uint64_t a = 0, b = 0;
        kern_return_t kr = m0_make_entry(size, &e);
        if (kr == KERN_SUCCESS)
            kr = m0_map_entry(&a, size, e, 0, 0, VM_PROT_READ | VM_PROT_WRITE);
        if (kr == KERN_SUCCESS && views == 2)
            kr = m0_map_entry(&b, size, e, 0, 0, VM_PROT_READ);
        if (kr != KERN_SUCCESS) {
            line("m0.mem.map=%s after %llu MiB", m0_kr(kr), (unsigned long long)(done / MIB));
            why = "no address space for another entry";
            break;
        }
        entries[made] = e;
        views_a[made] = a;
        views_b[made] = b;
        made++;
        for (uint64_t off0 = 0; off0 < size;) {
            uint64_t n = step_mib * MIB;
            if (n > size - off0)
                n = size - off0;
            volatile uint8_t* pa = (volatile uint8_t*)(uintptr_t)(a + off0);
            for (uint64_t off = 0; off < n; off += 4096)
                pa[off] = (uint8_t)((done + off0 + off) >> 12);
            if (views == 2) {
                const volatile uint8_t* pb = (const volatile uint8_t*)(uintptr_t)(b + off0);
                for (uint64_t off = 0; off < n; off += 4096)
                    (void)pb[off];
            }
            off0 += n;
            mem_info(&m);
            line("m0.mem.step=committed %llu MiB footprint %llu MiB peak %llu MiB limit_remaining %llu MiB "
                 "available %llu MiB (%llu ms)",
                 (unsigned long long)((done + off0) / MIB), (unsigned long long)(m.footprint / MIB),
                 (unsigned long long)(m.peak / MIB), (unsigned long long)(m.limit_remaining / MIB),
                 (unsigned long long)(m.available / MIB), (unsigned long long)((m0_now_ns() - t0) / 1000000));
        }
        done += size;
    }
    line("m0.mem.end=committed %llu MiB in %llu entries without being stopped: %s", (unsigned long long)(done / MIB),
         (unsigned long long)made, why);
    for (uint64_t i = 0; i < made; i++) {
        uint64_t size = i + 1 < made ? chunk : done - i * chunk; /* the last may be smaller */
        vm_deallocate(mach_task_self(), (vm_address_t)views_a[i], (vm_size_t)size);
        if (views_b[i])
            vm_deallocate(mach_task_self(), (vm_address_t)views_b[i], (vm_size_t)size);
        mach_port_deallocate(mach_task_self(), entries[i]);
    }
    free(views_a);
    free(views_b);
    free(entries);
    if (log_fd >= 0)
        close(log_fd);
    log_fd = -1;
    return m0_failures ? 1 : 0;
}
