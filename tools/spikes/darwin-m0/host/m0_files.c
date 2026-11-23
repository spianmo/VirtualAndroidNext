// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, probe `files`: a read-only disk image mapped as the kernel's
// host maps a read-only partition into its files area (K4: the file opened
// read-only, MAP_SHARED | MAP_FIXED with PROT_READ over a reservation,
// VM_INHERIT_NONE), every host page of it read; what that does to the
// process's footprint and to its jetsam limit.
//
//   m0 files [--mib N] [--passes N] [--log <path>]
//
// Writes a file of N MiB (default 4096) in TMPDIR, one distinct word per
// host page, fsyncs and closes it, opens it again read-only, reserves N
// MiB in a window and maps the file there, then reads one word per 16 KiB
// page through the mapping --passes times (default 2), checking each. After
// every GiB it prints, and writes with fsync to --log (the process may be
// killed), phys_footprint, TASK_VM_INFO limit_bytes_remaining,
// os_proc_available_memory() (iOS) and the mapping's resident pages
// (mincore). The default size is larger than the jetsam limit of a process
// without increased-memory-limit (about 3.3 GiB on an iPhone 17 Pro Max):
// a process charged for those pages would be killed.
#include "m0.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <TargetConditionals.h>
#include <mach/vm_map.h>
#if TARGET_OS_IPHONE
#include <os/proc.h>
#endif

#define MIB (1ull << 20)
#define GIB (1ull << 30)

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

struct files_info {
    uint64_t footprint, limit_remaining, available, resident;
};

static void files_info(struct files_info* f, const void* map, uint64_t len)
{
    memset(f, 0, sizeof(*f));
    task_vm_info_data_t info;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    memset(&info, 0, sizeof(info));
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) == KERN_SUCCESS) {
        f->footprint = info.phys_footprint;
        if (count >= TASK_VM_INFO_REV4_COUNT)
            f->limit_remaining = info.limit_bytes_remaining;
    }
#if TARGET_OS_IPHONE
    f->available = os_proc_available_memory();
#endif
    if (map && len) {
        static char vec[(64ull << 30) / M0_HOST_PAGE];
        uint64_t pages = len / M0_HOST_PAGE;
        if (pages <= sizeof(vec) && mincore((void*)(uintptr_t)map, (size_t)len, vec) == 0)
            for (uint64_t i = 0; i < pages; i++)
                f->resident += vec[i] & 1;
    }
}

static void report(const char* what, const struct files_info* f)
{
    line("m0.files.%s=footprint %llu MiB limit_remaining %llu MiB available %llu MiB resident %llu MiB", what,
         (unsigned long long)(f->footprint / MIB), (unsigned long long)(f->limit_remaining / MIB),
         (unsigned long long)(f->available / MIB), (unsigned long long)(f->resident * M0_HOST_PAGE / MIB));
}

int m0_probe_files(int argc, char** argv)
{
    uint64_t mib = 4096, passes = 2;
    const char* log_path = NULL;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--mib") && i + 1 < argc)
            mib = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--passes") && i + 1 < argc)
            passes = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--log") && i + 1 < argc)
            log_path = argv[++i];
        else {
            fprintf(stderr, "files: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    if (mib == 0 || mib > 65536 || passes == 0) {
        fprintf(stderr, "files: --mib 1..65536, --passes > 0\n");
        return 2;
    }
    m0_probe = "files";
    if (log_path) {
        log_fd = open(log_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (log_fd < 0)
            fprintf(stderr, "files: cannot open %s: %s\n", log_path, strerror(errno));
    }
    const uint64_t len = mib * MIB;
    struct files_info f0, f;
    files_info(&f0, NULL, 0);
    line("m0.files.size_mib=%llu", (unsigned long long)mib);
    report("start", &f0);

    /* the disk image: one distinct word per host page */
    char path[1024];
    const char* tmp = getenv("TMPDIR");
    snprintf(path, sizeof(path), "%s/m0-disk-XXXXXX", tmp && *tmp ? tmp : "/tmp");
    int wfd = mkstemp(path);
    if (!m0_check("create", wfd >= 0))
        return 1;
    const uint64_t chunk = 8 * MIB;
    uint64_t* buf = malloc(chunk);
    uint64_t t0 = m0_now_ns();
    int ok = buf != NULL;
    for (uint64_t off = 0; ok && off < len; off += chunk) {
        uint64_t n = len - off < chunk ? len - off : chunk;
        for (uint64_t i = 0; i < n / 8; i++)
            buf[i] = 0;
        for (uint64_t p = 0; p < n; p += M0_HOST_PAGE)
            buf[p / 8] = (off + p) ^ 0x5a5a5a5a00000000ull;
        ok = pwrite(wfd, buf, (size_t)n, (off_t)off) == (ssize_t)n;
    }
    free(buf);
    ok = ok && fsync(wfd) == 0;
    close(wfd);
    m0_check("write", ok);
    int fd = open(path, O_RDONLY);
    unlink(path);
    if (!ok || !m0_check("open_read_only", fd >= 0)) {
        if (fd >= 0)
            close(fd);
        return 1;
    }
    m0_kv("ms.write", "%llu", (unsigned long long)((m0_now_ns() - t0) / 1000000));
    files_info(&f, NULL, 0);
    report("written", &f);

    /* the files area: a reservation, the file mapped over it as the host does */
    uint64_t win = 0;
    if (!m0_check("reserve", m0_reserve(&win, len + M0_HOST_PAGE, 0, M0_HOST_PAGE - 1) == KERN_SUCCESS)) {
        close(fd);
        return 1;
    }
    void* map = mmap((void*)(uintptr_t)win, (size_t)len, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0);
    if (!m0_check("map", map == (void*)(uintptr_t)win)) {
        close(fd);
        return 1;
    }
    m0_check("inherit_none", vm_inherit(mach_task_self(), (vm_address_t)win, (vm_size_t)len, VM_INHERIT_NONE) ==
                                 KERN_SUCCESS);
    m0_kv("window", "%#llx +%llu MiB", (unsigned long long)win, (unsigned long long)mib);
    files_info(&f, map, len);
    report("mapped", &f);

    const volatile uint64_t* q = (const volatile uint64_t*)map;
    uint64_t bad = 0, max_fp = f.footprint, min_avail = f.available ? f.available : UINT64_MAX;
    t0 = m0_now_ns();
    for (uint64_t pass = 0; pass < passes; pass++) {
        for (uint64_t off = 0; off < len; off += M0_HOST_PAGE) {
            if (q[off / 8] != (off ^ 0x5a5a5a5a00000000ull))
                bad++;
            if ((off + M0_HOST_PAGE) % GIB == 0 || off + M0_HOST_PAGE == len) {
                files_info(&f, map, len);
                if (f.footprint > max_fp)
                    max_fp = f.footprint;
                if (f.available && f.available < min_avail)
                    min_avail = f.available;
                char what[64];
                snprintf(what, sizeof(what), "pass%llu.read_%llu_mib", (unsigned long long)pass + 1,
                         (unsigned long long)((off + M0_HOST_PAGE) / MIB));
                report(what, &f);
            }
        }
    }
    m0_kv("ms.read", "%llu for %llu passes", (unsigned long long)((m0_now_ns() - t0) / 1000000),
          (unsigned long long)passes);
    m0_check("contents", bad == 0);
    m0_kv("footprint_growth_mib", "%lld (largest seen less at start)",
          (long long)((int64_t)(max_fp - f0.footprint) / (int64_t)MIB));
    if (f0.available)
        m0_kv("available_drop_mib", "%lld (start less smallest seen)",
              (long long)((int64_t)(f0.available - (min_avail == UINT64_MAX ? f0.available : min_avail)) /
                          (int64_t)MIB));
    /* clean shared file pages: not in the footprint (64 MiB of slack for the
       probe's own allocations) */
    m0_check("not_in_footprint", max_fp < f0.footprint + 64 * MIB);
    munmap(map, (size_t)len);
    close(fd);
    vm_deallocate(mach_task_self(), (vm_address_t)win, (vm_size_t)(len + M0_HOST_PAGE));
    m0_kv("failures", "%d", m0_failures);
    if (log_fd >= 0)
        close(log_fd);
    log_fd = -1;
    return m0_failures ? 1 : 0;
}
