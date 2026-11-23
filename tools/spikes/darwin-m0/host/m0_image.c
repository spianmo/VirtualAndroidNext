// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, probe `image`: run the stand-in kernel image from an alias of
// the signed Mach-O section that holds it.
//
//   m0 image [--variant fixed|pie] [--source exe|dylib] [--dylib <path>]
//            [--ram-mib N] [--work-iters N] [--noise] [--copy-alias] [--controls]
//            [--cs-enforce]
//
// --noise interrupts the image's thread with signals and runs busy threads
// while the workloads run; --controls runs the negative controls (new
// executable memory from anonymous pages, a writable alias, a copy=TRUE
// alias); in child processes on macOS, in-process as the last steps
// elsewhere. --cs-enforce first turns on iOS's page-level code-signing
// enforcement for this process (macOS only needs it; iOS always has it).
#include "m0.h"
#include "m0_elf.h"
#include "../kimage/m0_bridge.h"

#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <TargetConditionals.h>
#include <libkern/OSCacheControl.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include <mach/vm_map.h>
#if TARGET_OS_OSX
#include <sys/wait.h>
#endif

uint64_t m0_work_ref(uint64_t iters, uint64_t seed); /* work.c, built by Apple clang */
int csops(pid_t pid, unsigned int ops, void* useraddr, size_t usersize);

/* ---- bridge functions the image calls ---- */

static uint64_t host_log(uint64_t str, uint64_t len)
{
    printf("m0.%s.kernel_log=%.*s\n", m0_probe, (int)len, (const char*)(uintptr_t)str);
    return len;
}

/* Index 0x1ff is past the 256 entries an 8-bit index can reach: a callee
   that trusts the caller's extension reads it. */
static uint64_t u8_lut[512];
__attribute__((noinline)) static uint64_t host_probe_u8(uint8_t index)
{
    return u8_lut[index];
}

__attribute__((noinline)) static int64_t host_probe_va(int64_t n, ...)
{
    va_list ap;
    int64_t s = 0;
    va_start(ap, n);
    for (int64_t i = 0; i < n && i < 8; i++)
        s += va_arg(ap, int64_t);
    va_end(ap);
    return s;
}

/* ---- the section ---- */

struct section_ref {
    const uint8_t* data;
    uint64_t size;
    const char* where;
};

static int find_section(const char* source, const char* dylib, const char* sect, struct section_ref* out,
                        char* why, size_t n)
{
    const struct mach_header_64* mh = NULL;
    if (strcmp(source, "exe") == 0) {
        mh = &_mh_execute_header;
        out->where = "executable";
    } else {
        void* h = dlopen(dylib, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            snprintf(why, n, "dlopen: %s", dlerror());
            return -1;
        }
        void* anchor = dlsym(h, "m0_kimage_anchor");
        Dl_info info;
        if (!anchor || !dladdr(anchor, &info)) {
            snprintf(why, n, "no m0_kimage_anchor in %s", dylib);
            return -1;
        }
        mh = (const struct mach_header_64*)info.dli_fbase;
        out->where = "dylib";
    }
    unsigned long size = 0;
    const uint8_t* p = getsectiondata(mh, "__TEXT", sect, &size);
    if (!p || size == 0) {
        snprintf(why, n, "no __TEXT,%s in the %s", sect, out->where);
        return -1;
    }
    out->data = p;
    out->size = size;
    return 0;
}

/* ---- noise: signals at the image's thread and busy threads ---- */

static atomic_int noise_stop;
static atomic_ulong noise_signals;
static pthread_t noise_target;

static void noise_handler(int sig)
{
    (void)sig;
    atomic_fetch_add_explicit(&noise_signals, 1, memory_order_relaxed);
}

static void* noise_kicker(void* arg)
{
    (void)arg;
    while (!atomic_load(&noise_stop)) {
        pthread_kill(noise_target, SIGUSR1);
        usleep(200);
    }
    return NULL;
}

static void* noise_spinner(void* arg)
{
    volatile uint64_t x = (uint64_t)(uintptr_t)arg;
    while (!atomic_load(&noise_stop))
        x = x * 6364136223846793005ull + 1;
    return NULL;
}

/* ---- negative controls ---- */

static const uint32_t ret_insns[2] = {0x91000400u /* add x0, x0, #1 */, 0xd65f03c0u /* ret */};

static int control_anon_exec(void)
{
    void* p = mmap(NULL, M0_HOST_PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED)
        return 10;
    memcpy(p, ret_insns, sizeof(ret_insns));
    if (mprotect(p, M0_HOST_PAGE, PROT_READ | PROT_EXEC) != 0) {
        printf("m0.%s.control.anon_mprotect_exec=errno %d (%s)\n", m0_probe, errno, strerror(errno));
        return 1;
    }
    printf("m0.%s.control.anon_mprotect_exec=allowed\n", m0_probe);
    m0_flush();
    sys_icache_invalidate(p, sizeof(ret_insns));
    uint64_t (*fn)(uint64_t) = (uint64_t (*)(uint64_t))p;
    uint64_t v = fn(41);
    char d[96];
    printf("m0.%s.control.anon_exec_ran=%llu page %s\n", m0_probe, (unsigned long long)v,
           m0_disposition_text(m0_page_disposition((uint64_t)(uintptr_t)p), d, sizeof(d)));
    return 0;
}

/* Unsigned file pages mapped executable: what code signing enforcement is
   for (CS_HARD refuses or CS_KILL kills); the alias must not be treated so. */
static int control_unsigned_file_exec(void)
{
    char path[1024];
    const char* tmp = getenv("TMPDIR");
    snprintf(path, sizeof(path), "%s/m0-code-XXXXXX", tmp ? tmp : "/tmp");
    int fd = mkstemp(path);
    if (fd < 0)
        return 10;
    unlink(path);
    uint8_t page[M0_HOST_PAGE];
    memset(page, 0, sizeof(page));
    memcpy(page, ret_insns, sizeof(ret_insns));
    if (write(fd, page, sizeof(page)) != (ssize_t)sizeof(page))
        return 11;
    void* p = mmap(NULL, M0_HOST_PAGE, PROT_READ | PROT_EXEC, MAP_PRIVATE, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        printf("m0.%s.control.unsigned_file_mmap_exec=errno %d (%s)\n", m0_probe, errno, strerror(errno));
        return 1;
    }
    printf("m0.%s.control.unsigned_file_mmap_exec=allowed\n", m0_probe);
    fflush(stdout);
    uint64_t (*fn)(uint64_t) = (uint64_t (*)(uint64_t))p;
    uint64_t v = fn(41);
    char d[96];
    printf("m0.%s.control.unsigned_file_exec_ran=%llu page %s\n", m0_probe, (unsigned long long)v,
           m0_disposition_text(m0_page_disposition((uint64_t)(uintptr_t)p), d, sizeof(d)));
    return 0;
}

static int control_copy_alias(uint64_t text, uint64_t len, uint64_t tail_off)
{
    vm_address_t dst = 0;
    vm_prot_t cur = 0, max = 0;
    kern_return_t kr = vm_remap(mach_task_self(), &dst, (vm_size_t)len, 0, VM_FLAGS_ANYWHERE,
                                mach_task_self(), (vm_address_t)text, TRUE, &cur, &max, VM_INHERIT_NONE);
    printf("m0.%s.control.copy_alias=%s cur=%#x max=%#x\n", m0_probe, m0_kr(kr), cur, max);
    if (kr != KERN_SUCCESS)
        return 1;
    fflush(stdout);
    uint64_t (*fn)(uint64_t) = (uint64_t (*)(uint64_t))(uintptr_t)(dst + tail_off);
    uint64_t v = fn(41);
    char d[96];
    printf("m0.%s.control.copy_alias_ran=%llu page %s\n", m0_probe, (unsigned long long)v,
           m0_disposition_text(m0_page_disposition(dst + (tail_off & ~(M0_HOST_PAGE - 1))), d, sizeof(d)));
    /* Now write to the copy: the page becomes private and unsigned. */
    kr = vm_protect(mach_task_self(), dst, (vm_size_t)M0_HOST_PAGE, FALSE, VM_PROT_READ | VM_PROT_WRITE);
    printf("m0.%s.control.copy_alias_make_writable=%s\n", m0_probe, m0_kr(kr));
    return 0;
}

#if TARGET_OS_OSX
/* Returns the wait status, or -1 after a timeout. */
static int in_child(const char* name, int (*fn)(uint64_t, uint64_t, uint64_t), uint64_t a, uint64_t b,
                    uint64_t c)
{
    fflush(stdout);
    pid_t pid = fork();
    if (pid == 0) {
        _exit(fn(a, b, c));
    }
    int status = 0;
    uint64_t deadline = m0_now_ns() + 5000000000ull;
    while (waitpid(pid, &status, WNOHANG) == 0) {
        if (m0_now_ns() > deadline) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
            printf("m0.%s.control.%s.child=timeout\n", m0_probe, name);
            return -1;
        }
        usleep(1000);
    }
    if (WIFSIGNALED(status))
        printf("m0.%s.control.%s.child=killed by signal %d\n", m0_probe, name, WTERMSIG(status));
    else
        printf("m0.%s.control.%s.child=exit %d\n", m0_probe, name, WEXITSTATUS(status));
    return status;
}
static int child_anon(uint64_t a, uint64_t b, uint64_t c) { (void)a; (void)b; (void)c; return control_anon_exec(); }
static int child_file(uint64_t a, uint64_t b, uint64_t c) { (void)a; (void)b; (void)c; return control_unsigned_file_exec(); }
/* The child inherits the signed section (not the window): copy from it. */
static int child_copy(uint64_t a, uint64_t b, uint64_t c) { return control_copy_alias(a, b, c); }
#endif

/*
 * iOS enforces code signing page by page for every process (CS_ENFORCEMENT:
 * an executable page must be a validated, untainted page of signed code).
 * macOS does not by default, but a process may turn it on for itself
 * (csops CS_OPS_SET_STATUS), which makes its VM map enforce like iOS.
 */
#define M0_CS_OPS_STATUS 0
#define M0_CS_OPS_SET_STATUS 9
#define M0_CS_HARD 0x100u
#define M0_CS_KILL 0x200u
#define M0_CS_ENFORCEMENT 0x1000u

static void print_csflags(const char* key)
{
    uint32_t f = 0;
    if (csops(getpid(), M0_CS_OPS_STATUS, &f, sizeof(f)) == 0)
        m0_kv(key, "%#x (valid %d, hard %d, kill %d, enforcement %d, runtime %d, debugged %d)", f, !!(f & 0x1),
              !!(f & M0_CS_HARD), !!(f & M0_CS_KILL), !!(f & M0_CS_ENFORCEMENT), !!(f & 0x10000),
              !!(f & 0x10000000));
}

static int cs_enforce(void)
{
    uint32_t f = M0_CS_ENFORCEMENT | M0_CS_HARD | M0_CS_KILL;
    return csops(getpid(), M0_CS_OPS_SET_STATUS, &f, sizeof(f));
}

/* ---- the probe ---- */

static void touch_pages(const volatile uint8_t* p, uint64_t len, uint64_t* sum)
{
    for (uint64_t off = 0; off < len; off += M0_HOST_PAGE)
        *sum += p[off];
}

int m0_probe_image(int argc, char** argv)
{
    const char* variant = "pie";
    const char* source = "exe";
    const char* dylib = NULL;
    uint64_t ram_mib = 256, iters = 20000000;
    int noise = 0, copy_alias = 0, controls = 0, enforce = 0;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--variant") && i + 1 < argc)
            variant = argv[++i];
        else if (!strcmp(argv[i], "--source") && i + 1 < argc)
            source = argv[++i];
        else if (!strcmp(argv[i], "--dylib") && i + 1 < argc)
            dylib = argv[++i];
        else if (!strcmp(argv[i], "--ram-mib") && i + 1 < argc)
            ram_mib = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--work-iters") && i + 1 < argc)
            iters = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--noise"))
            noise = 1;
        else if (!strcmp(argv[i], "--copy-alias"))
            copy_alias = 1;
        else if (!strcmp(argv[i], "--controls"))
            controls = 1;
        else if (!strcmp(argv[i], "--cs-enforce"))
            enforce = 1;
        else {
            fprintf(stderr, "image: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    if (!strcmp(source, "dylib") && !dylib) {
        fprintf(stderr, "image: --source dylib needs --dylib <path>\n");
        return 2;
    }
    m0_probe = "image";
    char why[256];

    print_csflags("csflags");
    if (enforce) {
        int rc = cs_enforce();
        m0_check("cs_enforce", rc == 0);
        print_csflags("csflags_enforced");
    }
    m0_kv("variant", "%s", variant);
    m0_kv("source", "%s", source);

    struct section_ref sec;
    const char* sect = !strcmp(variant, "fixed") ? "__van_kfixed" : "__van_kpie";
    if (find_section(source, dylib, sect, &sec, why, sizeof(why)) != 0) {
        m0_kv("error", "%s", why);
        m0_check("section", 0);
        return 1;
    }
    m0_kv("section", "__TEXT,%s in the %s, %llu bytes", sect, sec.where, (unsigned long long)sec.size);
    m0_check("section_16k_aligned", (uintptr_t)sec.data % M0_HOST_PAGE == 0);
    struct m0_region sr;
    if (m0_region((uint64_t)(uintptr_t)sec.data, &sr) == 0)
        m0_kv("section_region", "prot=%#x max=%#x share_mode=%u object=%#x ref=%u", sr.prot, sr.max_prot,
              sr.share_mode, sr.object_id, sr.ref_count);

    struct m0_elf elf;
    if (m0_elf_parse(sec.data, sec.size, &elf, why, sizeof(why)) != 0) {
        m0_kv("error", "%s", why);
        m0_check("elf", 0);
        return 1;
    }

    struct m0_vm_info vi0, vi1, vi2;
    m0_vm_info(&vi0);
    struct m0_load_opts lo = {
        .fixed = !strcmp(variant, "fixed"),
        .copy_alias = copy_alias,
        .ram_size = ram_mib << 20,
        .vmalloc_size = 1ull << 30,
    };
    struct m0_loaded L;
    if (m0_elf_load(&elf, sec.data, &lo, &L, why, sizeof(why)) != 0) {
        m0_kv("error", "%s", why);
        m0_check("load", 0);
        return 1;
    }
    m0_check("load", 1);
    m0_kv("window", "%#llx +%#llx", (unsigned long long)L.window, (unsigned long long)L.window_size);
    m0_kv("image_base", "%#llx (bias %#llx)", (unsigned long long)L.base, (unsigned long long)L.bias);
    m0_kv("alias_exec", "%#llx +%#llx cur=%#x max=%#x", (unsigned long long)L.alias_exec_addr,
          (unsigned long long)L.alias_exec_size, L.alias_cur, L.alias_max);
    m0_kv("relocations", "%llu", (unsigned long long)L.relocs);
    m0_kv("ns.reserve", "%llu", (unsigned long long)L.ns_reserve);
    m0_kv("ns.alias", "%llu", (unsigned long long)L.ns_alias);
    m0_kv("ns.ram_entry", "%llu", (unsigned long long)L.ns_ram);
    m0_kv("ns.copy", "%llu", (unsigned long long)L.ns_copy);
    m0_kv("ns.reloc", "%llu", (unsigned long long)L.ns_reloc);

    struct m0_region ar;
    if (m0_region(L.alias_exec_addr, &ar) == 0) {
        m0_kv("alias_region", "prot=%#x max=%#x share_mode=%u object=%#x ref=%u", ar.prot, ar.max_prot,
              ar.share_mode, ar.object_id, ar.ref_count);
        if (m0_region((uint64_t)(uintptr_t)sec.data + M0_HOST_PAGE, &sr) == 0)
            m0_check("alias_shares_section_object", copy_alias || sr.object_id == ar.object_id);
        m0_check("alias_not_writable", !(ar.prot & VM_PROT_WRITE) && !(ar.max_prot & VM_PROT_WRITE));
    }

    /* First touch of every text page through the alias: page-ins of signed
       file pages, which add nothing to the footprint. */
    uint64_t sum = 0, t0 = m0_now_ns();
    touch_pages((const volatile uint8_t*)(uintptr_t)L.alias_exec_addr, L.alias_exec_size, &sum);
    m0_kv("ns.touch_text", "%llu (%llu pages)", (unsigned long long)(m0_now_ns() - t0),
          (unsigned long long)(L.alias_exec_size / M0_HOST_PAGE));
    m0_vm_info(&vi1);
    m0_kv("footprint_delta_after_load_and_touch", "%lld",
          (long long)(vi1.footprint - vi0.footprint));

    for (int i = 0; i < 512; i++)
        u8_lut[i] = (uint64_t)i;
    struct m0_bridge b = {
        .abi = M0_BRIDGE_ABI,
        .size = sizeof(b),
        .ram_host = L.ram_after,
        .ram_size = L.ram_size,
        .work_iters = iters,
        .work_seed = 0x5eed,
        .log = host_log,
        .probe_u8 = (uint64_t)(uintptr_t)host_probe_u8,
        .probe_va = (uint64_t)(uintptr_t)host_probe_va,
    };
    struct m0_kresult r;
    memset(&r, 0, sizeof(r));

    pthread_t kicker = (pthread_t)0, spinners[16];
    int nspin = 0;
    if (noise) {
        signal(SIGUSR1, noise_handler);
        noise_target = pthread_self();
        atomic_store(&noise_stop, 0);
        pthread_create(&kicker, NULL, noise_kicker, NULL);
        long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
        nspin = ncpu > 16 ? 16 : (int)ncpu;
        for (int i = 0; i < nspin; i++)
            pthread_create(&spinners[i], NULL, noise_spinner, (void*)(uintptr_t)(i + 1));
    }
    m0_kv("next", "enter the image through the alias");
    m0_flush();
    t0 = m0_now_ns();
    m0_kimage_entry_fn entry = (m0_kimage_entry_fn)(uintptr_t)L.entry;
    uint64_t rc = entry(&b, &r);
    uint64_t ns_entry = m0_now_ns() - t0;
    if (noise) {
        atomic_store(&noise_stop, 1);
        pthread_join(kicker, NULL);
        for (int i = 0; i < nspin; i++)
            pthread_join(spinners[i], NULL);
        m0_kv("noise_signals", "%lu", (unsigned long)atomic_load(&noise_signals));
        m0_kv("noise_spinners", "%d", nspin);
    }
    m0_kv("ns.entry", "%llu", (unsigned long long)ns_entry);
    m0_check("entry_returned_0", rc == 0);
    m0_check("result_magic", r.magic == M0_KRESULT_MAGIC);
    m0_kv("checks", "%#llx", (unsigned long long)r.checks);
    m0_check("bss_zero", r.checks & M0_CHECK_BSS_ZERO);
    m0_check("data_init", r.checks & M0_CHECK_DATA_INIT);
    m0_check("rodata", r.checks & M0_CHECK_RODATA);
    m0_check("fn_table", r.checks & M0_CHECK_FN_TABLE);
    m0_check("str_ptr", r.checks & M0_CHECK_STR_PTR);
    m0_check("ram_write", r.checks & M0_CHECK_RAM_WRITE);
    m0_check("data_write", r.checks & M0_CHECK_DATA_WRITE);
    m0_check("last_text_page_executed", r.checks & M0_CHECK_FILL_TAIL);
    m0_check("entry_address", r.entry == L.entry);
    /* The executed alias pages are signed pages: validated, not tainted. */
    char dtext[96];
    int d_alias = m0_page_disposition(L.alias_exec_addr);
    int d_entry = m0_page_disposition(M0_ALIGN_DOWN(L.entry, M0_HOST_PAGE));
    int d_last = m0_page_disposition(L.alias_exec_addr + L.alias_exec_size - M0_HOST_PAGE);
    m0_kv("page.alias_first", "%s", m0_disposition_text(d_alias, dtext, sizeof(dtext)));
    m0_kv("page.alias_entry", "%s", m0_disposition_text(d_entry, dtext, sizeof(dtext)));
    m0_kv("page.alias_last", "%s", m0_disposition_text(d_last, dtext, sizeof(dtext)));
    m0_kv("page.section_entry", "%s",
          m0_disposition_text(m0_page_disposition((uint64_t)(uintptr_t)sec.data +
                                                  (M0_ALIGN_DOWN(L.entry, M0_HOST_PAGE) - L.base)),
                              dtext, sizeof(dtext)));
    m0_check("executed_alias_pages_cs_validated",
             d_entry >= 0 && d_last >= 0 && (d_entry & VM_PAGE_QUERY_PAGE_CS_VALIDATED) &&
                 (d_last & VM_PAGE_QUERY_PAGE_CS_VALIDATED) &&
                 !((d_entry | d_last) & VM_PAGE_QUERY_PAGE_CS_TAINTED));

    uint64_t ref = m0_work_ref(iters, 0x5eed);
    m0_kv("work.ref", "%#llx", (unsigned long long)ref);
    m0_kv("work.fixed_x18", "%#llx", (unsigned long long)r.work_fixed);
    m0_kv("work.uses_x18", "%#llx", (unsigned long long)r.work_x18);
    m0_check("work_fixed_x18_matches_reference", r.work_fixed == ref);
    m0_kv("work.uses_x18_matches_reference", "%s", r.work_x18 == ref ? "yes" : "no");
    m0_kv("abi.u8_dirty_upper_bits_result", "%#llx (a correct 8-bit index gives 0xff)",
          (unsigned long long)r.probe_u8);
    m0_kv("abi.variadic_result", "%lld (AAPCS64 caller, Darwin callee; 60 if compatible)",
          (long long)r.probe_va);

    /* The RAM is one memory entry: a second view sees what the image wrote. */
    uint64_t view = 0;
    kern_return_t kr = m0_map_entry(&view, L.ram_entry_size, L.ram_entry, 0, 0, VM_PROT_READ);
    if (m0_check("second_ram_view", kr == KERN_SUCCESS)) {
        const volatile uint64_t* v =
            (const volatile uint64_t*)(uintptr_t)(view + (L.ram_after - L.text_end));
        int ok = 1;
        for (uint64_t i = 0; i < L.ram_size / 8; i += 512)
            ok &= v[i] == (0x4d30000000000000ull | i);
        m0_check("second_view_sees_kernel_writes", ok);
        vm_deallocate(mach_task_self(), (vm_address_t)view, (vm_size_t)L.ram_entry_size);
    }
    m0_vm_info(&vi2);
    m0_kv("footprint_delta_after_run", "%lld", (long long)(vi2.footprint - vi0.footprint));

    /* A writable alias of the executable segment must not be possible. */
    kr = vm_protect(mach_task_self(), (vm_address_t)L.alias_exec_addr, (vm_size_t)M0_HOST_PAGE, FALSE,
                    VM_PROT_READ | VM_PROT_WRITE);
    m0_kv("make_alias_writable", "%s", m0_kr(kr));
    m0_check("alias_cannot_become_writable", kr != KERN_SUCCESS);

    if (controls) {
        /* m0_fill_tail (add x0, x0, #1; ret) is the last code of the executable segment. */
        uint64_t tail_off = 0;
        for (int i = 0; i < elf.nload; i++) {
            if (!(elf.load[i].flags & M0_PF_X))
                continue;
            const uint8_t* seg = sec.data + elf.load[i].off;
            for (uint64_t off = elf.load[i].filesz & ~3ull; off >= 8; off -= 4)
                if (!memcmp(seg + off - 8, ret_insns, 8)) {
                    tail_off = (elf.load[i].off % M0_HOST_PAGE) + off - 8;
                    break;
                }
        }
        m0_kv("control.tail_offset", "%#llx", (unsigned long long)tail_off);
#if TARGET_OS_OSX
        int st_anon = in_child("anon_exec", child_anon, 0, 0, 0);
        int st_file = in_child("unsigned_file_exec", child_file, 0, 0, 0);
        int st_copy = in_child("copy_alias", child_copy, L.alias_exec_src, L.alias_exec_size, tail_off);
        m0_check("copy_alias_child_ran", st_copy >= 0 && WIFEXITED(st_copy) && WEXITSTATUS(st_copy) == 0);
        if (enforce) {
            /* The negative controls: enforcement is real in this process. */
            m0_check("enforced_kills_anon_exec", st_anon >= 0 && WIFSIGNALED(st_anon) && WTERMSIG(st_anon) == SIGKILL);
            m0_check("enforced_kills_unsigned_file_exec",
                     st_file >= 0 && WIFSIGNALED(st_file) && WTERMSIG(st_file) == SIGKILL);
        }
#else
        /* No fork: the ones that may kill the process come last. */
        printf("m0.%s.control.next=copy_alias\n", m0_probe);
        m0_flush();
        control_copy_alias(L.alias_exec_addr, L.alias_exec_size, tail_off);
        printf("m0.%s.control.next=unsigned_file_exec\n", m0_probe);
        m0_flush();
        control_unsigned_file_exec();
        printf("m0.%s.control.next=anon_exec\n", m0_probe);
        m0_flush();
        control_anon_exec();
        m0_flush();
#endif
    }
    m0_elf_unload(&L);
    m0_kv("failures", "%d", m0_failures);
    return m0_failures ? 1 : 0;
}
