// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, `m0_big`: alias a large signed section into a window and execute
// its last instruction through the alias; reports the cost of the remap and
// of touching every page, and the footprint.
//
//   m0_big --dylib <path> [--cs-enforce]
//                              __TEXT,__van_kbig of a dylib that holds
//                              nothing else (a kernel framework)
//   m0_bigseg_<N> [--cs-enforce]
//                              __VAN_KTEXT,__van_kbig: its own r-x segment
//                              of the executable
//   m0 big --dylib <path>      the same probe in the iOS app (M0_APP), on a
//                              framework embedded in the app
//
// --cs-enforce turns on page-level code-signing enforcement first, as iOS
// has it (see m0_image.c).
//
// A section larger than the branch range (128 MiB) between an executable's
// code and its stubs cannot be linked (ld64 cannot place branch islands
// across it), hence these two layouts.
#include "m0.h"

#include <stdio.h>
#include <string.h>

#include <dlfcn.h>
#include <unistd.h>
#include <mach-o/getsect.h>
#include <mach-o/ldsyms.h>
#include <mach/vm_map.h>

#ifdef M0_BIGSEG
extern char m0_big_tail[];
#endif

int csops(pid_t pid, unsigned int ops, void* useraddr, size_t usersize);
int m0_probe_big(int argc, char** argv);

/* argv[0] is the program (or probe) name, as for main() */
static int big(int argc, char** argv)
{
    m0_probe = "bigtext";
    unsigned long size = 0;
    const uint8_t* sec = NULL;
    const char* tail_sym = NULL;
    if (argc > 1 && !strcmp(argv[argc - 1], "--cs-enforce")) {
        uint32_t f = 0x1000u | 0x100u | 0x200u, g = 0; /* CS_ENFORCEMENT | CS_HARD | CS_KILL */
        m0_check("cs_enforce", csops(getpid(), 9 /* CS_OPS_SET_STATUS */, &f, sizeof(f)) == 0 &&
                                   csops(getpid(), 0, &g, sizeof(g)) == 0 && (g & 0x1000u));
        argc--;
    }
#ifdef M0_BIGSEG
    (void)argv;
    sec = getsectiondata(&_mh_execute_header, "__VAN_KTEXT", "__van_kbig", &size);
    tail_sym = m0_big_tail;
    m0_kv("layout", "own segment __VAN_KTEXT of the executable");
#else
    if (argc != 3 || strcmp(argv[1], "--dylib") != 0) {
        fprintf(stderr, "usage: m0_big --dylib <path>\n");
        return 2;
    }
    void* h = dlopen(argv[2], RTLD_NOW | RTLD_LOCAL);
    Dl_info info;
    tail_sym = h ? dlsym(h, "m0_big_tail") : NULL;
    if (!m0_check("dlopen", tail_sym && dladdr(tail_sym, &info)))
        return 1;
    sec = getsectiondata((const struct mach_header_64*)info.dli_fbase, "__TEXT", "__van_kbig", &size);
    m0_kv("layout", "__TEXT of a dylib");
#endif
    if (!m0_check("section", sec != NULL && size > 0))
        return 1;
    m0_kv("section_mib", "%lu", size >> 20);
    m0_check("section_16k_aligned", (uintptr_t)sec % M0_HOST_PAGE == 0);
    uint64_t len = M0_ALIGN_UP(size, M0_HOST_PAGE);
    struct m0_vm_info v0, v1;
    m0_vm_info(&v0);
    uint64_t win = 0;
    if (!m0_check("reserve", m0_reserve(&win, len + (1ull << 30), 0, (2u << 20) - 1) == KERN_SUCCESS))
        return 1;
    vm_prot_t cur = 0, max = 0;
    uint64_t t0 = m0_now_ns();
    kern_return_t kr = m0_alias(win, (uint64_t)(uintptr_t)sec, len, 0, &cur, &max);
    uint64_t dt = m0_now_ns() - t0;
    m0_kv("alias", "%s cur=%#x max=%#x", m0_kr(kr), cur, max);
    if (!m0_check("alias_executable", kr == KERN_SUCCESS && (cur & VM_PROT_EXECUTE)))
        return 1;
    m0_kv("ns.alias", "%llu", (unsigned long long)dt);
    uint64_t tail_off = (uint64_t)(uintptr_t)tail_sym - (uint64_t)(uintptr_t)sec;
    /* The section's own code first (the loader mapped it), then the alias. */
    uint64_t (*own)(uint64_t) = (uint64_t (*)(uint64_t))(uintptr_t)tail_sym;
    m0_check("last_page_executes_in_place", own(41) == 42);
    uint64_t (*tail)(uint64_t) = (uint64_t (*)(uint64_t))(uintptr_t)(win + tail_off);
    m0_kv("next", "call the last page through the alias");
    m0_flush();
    t0 = m0_now_ns();
    uint64_t r = tail(41);
    m0_kv("ns.first_call_last_page", "%llu", (unsigned long long)(m0_now_ns() - t0));
    m0_check("last_page_executes_through_alias", r == 42);
    char d[96];
    m0_kv("page.alias_last", "%s",
          m0_disposition_text(m0_page_disposition(M0_ALIGN_DOWN(win + tail_off, M0_HOST_PAGE)), d, sizeof(d)));
    m0_kv("page.section_last", "%s",
          m0_disposition_text(m0_page_disposition(M0_ALIGN_DOWN((uint64_t)(uintptr_t)tail_sym, M0_HOST_PAGE)), d,
                              sizeof(d)));
    uint64_t sum = 0;
    t0 = m0_now_ns();
    for (uint64_t off = 0; off < len; off += M0_HOST_PAGE)
        sum += *(const volatile uint8_t*)(uintptr_t)(win + off);
    dt = m0_now_ns() - t0;
    m0_kv("ns.touch_all_pages", "%llu (%llu pages, %llu ns/page)", (unsigned long long)dt,
          (unsigned long long)(len / M0_HOST_PAGE), (unsigned long long)(dt / (len / M0_HOST_PAGE)));
    m0_vm_info(&v1);
    m0_kv("footprint_delta_mib", "%lld", (long long)((int64_t)(v1.footprint - v0.footprint) >> 20));
    m0_check("no_footprint_for_text", (int64_t)(v1.footprint - v0.footprint) < (int64_t)(len / 16));
    m0_kv("sum", "%llu", (unsigned long long)sum);
    vm_deallocate(mach_task_self(), (vm_address_t)win, (vm_size_t)(len + (1ull << 30)));
    m0_kv("failures", "%d", m0_failures);
    return m0_failures ? 1 : 0;
}

int m0_probe_big(int argc, char** argv)
{
    /* big() takes the probe's arguments after a name, as main() */
    char* args[8] = {"big"};
    if (argc > 6)
        return 2;
    for (int i = 0; i < argc; i++)
        args[i + 1] = argv[i];
    return big(argc + 1, args);
}

#ifndef M0_APP
int main(int argc, char** argv)
{
    return big(argc, argv);
}
#endif
