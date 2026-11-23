/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Spike M0 (Darwin host): shared helpers of the probes. Every probe prints
 * `m0.<probe>.<key>=<value>` lines; `check.<name>=pass|FAIL` lines are
 * requirements of the design (a FAIL makes the probe exit 1), the others are
 * measurements and facts.
 */
#ifndef M0_H
#define M0_H

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include <mach/mach.h>

#ifdef __cplusplus
extern "C" {
#endif

#define M0_HOST_PAGE 0x4000ull
#define M0_ALIGN_UP(v, a) (((v) + (a) - 1) & ~((uint64_t)(a) - 1))
#define M0_ALIGN_DOWN(v, a) ((v) & ~((uint64_t)(a) - 1))

extern const char* m0_probe;  /* name printed in front of every key */
extern int m0_failures;

void m0_kv(const char* key, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
int m0_check(const char* name, int ok);
uint64_t m0_now_ns(void);
/* Flushes stdout; in the iOS app also waits until the copy to the log file
   has caught up, before a step that may end the process. */
void m0_flush(void);
/* The code-signing status of this process (csops), as a key */
void m0_csflags(const char* key);

struct m0_vm_info {
    uint64_t footprint;   /* phys_footprint */
    uint64_t min_address; /* lowest address the task may map */
    uint64_t max_address; /* end of the task's map */
};
int m0_vm_info(struct m0_vm_info* out);
const char* m0_kr(kern_return_t kr);

/*
 * Window helpers (vm_* calls exist on iOS and macOS; mach_vm.h is macOS
 * only). A reservation is VM_PROT_NONE with max VM_PROT_NONE; later
 * mappings replace parts of it with VM_FLAGS_OVERWRITE, so no gap ever
 * opens for an unrelated allocation, and releasing a part maps the
 * reservation over it again.
 */
kern_return_t m0_reserve(uint64_t* addr, uint64_t size, int fixed, uint64_t align_mask);
kern_return_t m0_unreserve_range(uint64_t addr, uint64_t size);
kern_return_t m0_alias(uint64_t dst, uint64_t src, uint64_t size, int copy, vm_prot_t* cur, vm_prot_t* max);
kern_return_t m0_map_entry(uint64_t* addr, uint64_t size, mach_port_t entry, uint64_t offset,
                           int fixed, vm_prot_t prot);
kern_return_t m0_make_entry(uint64_t size, mach_port_t* entry);

struct m0_region {
    uint64_t start, size;
    vm_prot_t prot, max_prot;
    uint32_t share_mode, object_id, ref_count, pages_resident;
    int user_tag;
};
int m0_region(uint64_t addr, struct m0_region* out);
/* The first top-level region at or above addr (user_tag -1 for a submap). */
int m0_region_next(uint64_t addr, struct m0_region* out);
/* vm_map_page_query() disposition of the page at addr (VM_PAGE_QUERY_PAGE_*,
   with the code-signing bits CS_VALIDATED 0x100, CS_TAINTED 0x200,
   CS_NX 0x400), or -1; and a short text for it. */
int m0_page_disposition(uint64_t addr);
const char* m0_disposition_text(int d, char* buf, size_t n);

/*
 * Fault guard for probes: runs fn(arg) and reports whether it faulted
 * (SIGSEGV or SIGBUS), with the signal and fault address. Uses sigsetjmp
 * from the probe's own handler; not async-safe beyond what the probes need.
 */
struct m0_fault {
    int faulted;
    int signo;
    uint64_t addr;
};
void m0_guard(void (*fn)(void*), void* arg, struct m0_fault* out);

/* Probes. */
int m0_probe_image(int argc, char** argv);
int m0_probe_window(int argc, char** argv);
int m0_probe_pages(int argc, char** argv);
int m0_probe_faults(int argc, char** argv);
int m0_probe_x18(int argc, char** argv);
int m0_probe_mem(int argc, char** argv);
int m0_probe_files(int argc, char** argv);
int m0_probe_big(int argc, char** argv);

#ifdef __cplusplus
}
#endif

#endif
