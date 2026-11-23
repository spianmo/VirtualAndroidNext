// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, probe `window`: the per-process reservation for image + RAM +
// vmalloc, and guest RAM as a memory entry that can be mapped more than once.
//
//   m0 window [--max-entry-gib N] [--touch-mib N]
//
// Reports the task's address range, the largest reservation anywhere, which
// fixed bases can be reserved, the largest RAM entry that can be created
// and mapped, view coherence and footprint (an entry mapped twice counts
// once), what each discard advice does to footprint and contents, the cost
// of 16 KiB mappings inside the window (vmalloc-style), and the same for
// file-backed and remapped anonymous RAM.
#include "m0.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <mach/vm_map.h>

#define GIB (1ull << 30)
#define MIB (1ull << 20)

static int64_t fp_delta(const struct m0_vm_info* a, const struct m0_vm_info* b)
{
    return (int64_t)(b->footprint - a->footprint);
}

static void fill(volatile uint8_t* p, uint64_t len, uint8_t v)
{
    for (uint64_t i = 0; i < len; i += 4096)
        p[i] = v;
}

static int all_eq(const volatile uint8_t* p, uint64_t len, uint8_t v)
{
    for (uint64_t i = 0; i < len; i += 4096)
        if (p[i] != v)
            return 0;
    return 1;
}

static const char* contents(const volatile uint8_t* p, uint64_t len, uint8_t old)
{
    if (all_eq(p, len, old))
        return "kept";
    if (all_eq(p, len, 0))
        return "zero";
    return "mixed";
}

int m0_probe_window(int argc, char** argv)
{
    uint64_t max_entry_gib = 64, touch_mib = 256;
    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--max-entry-gib") && i + 1 < argc)
            max_entry_gib = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "--touch-mib") && i + 1 < argc)
            touch_mib = strtoull(argv[++i], NULL, 0);
        else {
            fprintf(stderr, "window: unknown argument %s\n", argv[i]);
            return 2;
        }
    }
    m0_probe = "window";
    struct m0_vm_info vi;
    m0_vm_info(&vi);
    m0_kv("page_size", "vm_page_size=%lu vm_kernel_page_size=%lu getpagesize=%d", (unsigned long)vm_page_size,
          (unsigned long)vm_kernel_page_size, getpagesize());
    m0_check("host_page_16k", vm_page_size == M0_HOST_PAGE);
    m0_kv("task_address_range", "%#llx..%#llx (%llu GiB)", (unsigned long long)vi.min_address,
          (unsigned long long)vi.max_address, (unsigned long long)((vi.max_address - vi.min_address) / GIB));

    /* 0. What already occupies the address space: every region of 256 MiB or
       more (user tags: mach/vm_statistics.h VM_MEMORY_*; 1-11 malloc, 30
       stack, 32 and 35 the shared region). */
    struct m0_region r;
    for (uint64_t at = 0, i = 0; i < 100000 && m0_region_next(at, &r) == 0; i++) {
        if (r.size >= (256ull << 20)) {
            char key[64];
            snprintf(key, sizeof(key), "occupied.%#llx", (unsigned long long)r.start);
            m0_kv(key, "+%llu MiB tag=%d prot=%#x max=%#x share_mode=%u", (unsigned long long)(r.size >> 20),
                  r.user_tag, r.prot, r.max_prot, r.share_mode);
        }
        at = r.start + r.size;
    }

    /* 1. Largest reservation anywhere (GiB granularity). */
    uint64_t lo = 0, hi = 0;
    for (uint64_t s = 1ull << 47; s >= GIB; s >>= 1) {
        uint64_t a = 0;
        if (m0_reserve(&a, s, 0, 0) == KERN_SUCCESS) {
            vm_deallocate(mach_task_self(), (vm_address_t)a, (vm_size_t)s);
            lo = s;
            hi = s * 2;
            break;
        }
    }
    while (hi - lo > GIB) {
        uint64_t mid = M0_ALIGN_DOWN(lo + (hi - lo) / 2, GIB), a = 0;
        if (m0_reserve(&a, mid, 0, 0) == KERN_SUCCESS) {
            vm_deallocate(mach_task_self(), (vm_address_t)a, (vm_size_t)mid);
            lo = mid;
        } else {
            hi = mid;
        }
    }
    m0_kv("largest_reservation_anywhere_gib", "%llu", (unsigned long long)(lo / GIB));
    uint64_t t0 = m0_now_ns(), a = 0;
    kern_return_t kr = m0_reserve(&a, lo, 0, 0);
    m0_kv("ns.reserve_largest", "%llu at %#llx (%s)", (unsigned long long)(m0_now_ns() - t0),
          (unsigned long long)a, m0_kr(kr));
    if (kr == KERN_SUCCESS)
        vm_deallocate(mach_task_self(), (vm_address_t)a, (vm_size_t)lo);

    /* 1b. The freestanding kernel's window lies above its user address
       space, 2^39 (runtime: kUserTop): a 16 GiB reservation searched from
       there (VM_FLAGS_ANYWHERE starts at the given address). */
    a = 1ull << 39;
    kr = m0_reserve(&a, 16 * GIB, 0, 0);
    m0_kv("reserve_16g_from_2p39", "%s at %#llx", m0_kr(kr), (unsigned long long)(kr == KERN_SUCCESS ? a : 0));
    if (kr == KERN_SUCCESS)
        vm_deallocate(mach_task_self(), (vm_address_t)a, (vm_size_t)(16 * GIB));
    m0_kv("kernel_window_possible", "%s", kr == KERN_SUCCESS && a >= (1ull << 39) ? "yes" : "no");

    /* 2. Fixed bases (16 GiB each) a link address could use. */
    static const uint64_t bases[] = {0x300000000ull, 0x400000000ull, 0x800000000ull, 0x1000000000ull,
                                     0x4000000000ull, 0x10000000000ull, 0x400000000000ull};
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++) {
        uint64_t b = bases[i];
        vm_address_t at = (vm_address_t)b;
        kr = vm_map(mach_task_self(), &at, 16 * GIB, 0, VM_FLAGS_FIXED, MEMORY_OBJECT_NULL, 0, FALSE,
                       VM_PROT_NONE, VM_PROT_NONE, VM_INHERIT_NONE);
        char key[64];
        snprintf(key, sizeof(key), "fixed_16g_at_%#llx", (unsigned long long)b);
        m0_kv(key, "%s", m0_kr(kr));
        if (kr == KERN_SUCCESS)
            vm_deallocate(mach_task_self(), at, 16 * GIB);
    }

    /* 3. The probe window: 64 GiB (or less) anywhere. */
    uint64_t wsize = lo < 64 * GIB ? M0_ALIGN_DOWN(lo / 2, GIB) : 64 * GIB, win = 0;
    /* RAM views at window + 1 GiB, 16 KiB maps in the last 320 MiB */
    if (!m0_check("window_at_least_2_gib", wsize >= 2 * GIB))
        return 1;
    if (!m0_check("reserve_window", m0_reserve(&win, wsize, 0, GIB - 1) == KERN_SUCCESS))
        return 1;
    m0_kv("window", "%#llx +%llu GiB", (unsigned long long)win, (unsigned long long)(wsize / GIB));

    /* 4. Largest RAM entry that can be created and mapped into the window. */
    uint64_t best = 0;
    for (uint64_t g = 1; g <= max_entry_gib && g * GIB <= wsize; g *= 2) {
        mach_port_t e = MACH_PORT_NULL;
        t0 = m0_now_ns();
        kr = m0_make_entry(g * GIB, &e);
        uint64_t at = win;
        if (kr == KERN_SUCCESS)
            kr = m0_map_entry(&at, g * GIB, e, 0, 1, VM_PROT_READ | VM_PROT_WRITE);
        uint64_t dt = m0_now_ns() - t0;
        char key[64];
        snprintf(key, sizeof(key), "ram_entry_%llug", (unsigned long long)g);
        m0_kv(key, "%s (%llu us)", m0_kr(kr), (unsigned long long)(dt / 1000));
        if (kr == KERN_SUCCESS) {
            best = g;
            m0_unreserve_range(win, g * GIB);
        }
        if (e != MACH_PORT_NULL)
            mach_port_deallocate(mach_task_self(), e);
        if (kr != KERN_SUCCESS)
            break;
    }
    m0_kv("largest_ram_entry_gib", "%llu", (unsigned long long)best);

    /* 5. Views: RAM in the window and a second mapping elsewhere. */
    uint64_t ram = touch_mib * MIB;
    mach_port_t entry;
    if (!m0_check("entry", m0_make_entry(ram, &entry) == KERN_SUCCESS))
        return 1;
    uint64_t A = win + GIB, B = 0, C = 0;
    m0_check("map_in_window_overwrite", m0_map_entry(&A, ram, entry, 0, 1, VM_PROT_READ | VM_PROT_WRITE) == KERN_SUCCESS);
    m0_check("map_second_view", m0_map_entry(&B, ram, entry, 0, 0, VM_PROT_READ | VM_PROT_WRITE) == KERN_SUCCESS);
    m0_check("map_read_only_view", m0_map_entry(&C, ram, entry, 0, 0, VM_PROT_READ) == KERN_SUCCESS);
    struct m0_vm_info f0, f1, f2, f3;
    m0_vm_info(&f0);
    fill((volatile uint8_t*)(uintptr_t)A, ram, 0xa5);
    m0_vm_info(&f1);
    m0_check("views_coherent_rw", all_eq((volatile uint8_t*)(uintptr_t)B, ram, 0xa5));
    m0_vm_info(&f2);
    m0_check("views_coherent_ro", all_eq((volatile uint8_t*)(uintptr_t)C, ram, 0xa5));
    m0_vm_info(&f3);
    fill((volatile uint8_t*)(uintptr_t)B, MIB, 0x5a);
    m0_check("writes_through_second_view_visible", all_eq((volatile uint8_t*)(uintptr_t)A, MIB, 0x5a));
    m0_kv("footprint_delta_touch_mib", "%lld (after writing %llu MiB through the window view)",
          (long long)(fp_delta(&f0, &f1) / (int64_t)MIB), (unsigned long long)touch_mib);
    /* A fact with consequences: phys_footprint charges every mapping that
       touches a page of the entry, so a second view that reads all of RAM
       doubles it. */
    m0_kv("footprint_delta_reading_second_view_mib", "%lld", (long long)(fp_delta(&f1, &f2) / (int64_t)MIB));
    m0_kv("footprint_delta_reading_third_view_mib", "%lld", (long long)(fp_delta(&f2, &f3) / (int64_t)MIB));
    struct m0_region rA, rB;
    if (m0_region(A, &rA) == 0 && m0_region(B, &rB) == 0)
        m0_kv("views_object", "window %#x share_mode %u, second %#x share_mode %u", rA.object_id, rA.share_mode,
              rB.object_id, rB.share_mode);

    /* 6. Discard: what each advice does to footprint and to the other view. */
    static const struct {
        const char* name;
        int advice;
    } adv[] = {{"MADV_DONTNEED", MADV_DONTNEED}, {"MADV_FREE", MADV_FREE},
               {"MADV_FREE_REUSABLE", MADV_FREE_REUSABLE}};
    uint64_t chunk = ram / 4;
    for (size_t i = 0; i < 3; i++) {
        volatile uint8_t* pa = (volatile uint8_t*)(uintptr_t)(A + i * chunk);
        volatile uint8_t* pb = (volatile uint8_t*)(uintptr_t)(B + i * chunk);
        fill(pa, chunk, (uint8_t)(0x10 + i));
        struct m0_vm_info g0, g1;
        m0_vm_info(&g0);
        int rc = madvise((void*)pa, chunk, adv[i].advice);
        int err = rc ? errno : 0;
        m0_vm_info(&g1);
        char key[80];
        snprintf(key, sizeof(key), "discard.%s", adv[i].name);
        m0_kv(key, "rc=%d errno=%d footprint %lld MiB of %llu, other view %s", rc, err,
              (long long)(fp_delta(&g0, &g1) / (int64_t)MIB), (unsigned long long)(chunk / MIB),
              contents(pb, chunk, (uint8_t)(0x10 + i)));
        if (adv[i].advice == MADV_FREE_REUSABLE)
            madvise((void*)pa, chunk, MADV_FREE_REUSE);
    }
    /* Discard by replacing the range with a fresh entry slice is not possible
       (an entry has no hole punch); a whole-entry swap is: map a new entry. */

    /* 7. 16 KiB mappings inside the window, vmalloc-style: map one entry page
       at a time and give it back to the reservation. */
    /* at the window's end, after the RAM view (the window is small on iOS
       without extended virtual addressing) */
    uint64_t n = 20000, vm = win + wsize - n * M0_HOST_PAGE;
    m0_kv("vmalloc_area", "window + %llu MiB, %llu pages", (unsigned long long)((vm - win) / MIB),
          (unsigned long long)n);
    t0 = m0_now_ns();
    int ok = 1;
    for (uint64_t i = 0; i < n; i++) {
        uint64_t at = vm + i * M0_HOST_PAGE;
        ok &= m0_map_entry(&at, M0_HOST_PAGE, entry, (i % (ram / M0_HOST_PAGE)) * M0_HOST_PAGE, 1,
                           VM_PROT_READ | VM_PROT_WRITE) == KERN_SUCCESS;
    }
    uint64_t dt_map = m0_now_ns() - t0;
    m0_check("vmalloc_style_maps", ok);
    m0_check("vmalloc_alias_coherent", *(volatile uint8_t*)(uintptr_t)(vm + 5 * M0_HOST_PAGE + 8) ==
                                           *(volatile uint8_t*)(uintptr_t)(A + 5 * M0_HOST_PAGE + 8));
    t0 = m0_now_ns();
    for (uint64_t i = 0; i < n; i++)
        m0_unreserve_range(vm + i * M0_HOST_PAGE, M0_HOST_PAGE);
    uint64_t dt_unmap = m0_now_ns() - t0;
    m0_kv("ns_per_16k_map", "%llu", (unsigned long long)(dt_map / n));
    m0_kv("ns_per_16k_unmap", "%llu", (unsigned long long)(dt_unmap / n));
    t0 = m0_now_ns();
    for (uint64_t i = 0; i < n; i++) {
        vm_prot_t cur, max;
        m0_alias(vm + i * M0_HOST_PAGE, A + (i % (ram / M0_HOST_PAGE)) * M0_HOST_PAGE, M0_HOST_PAGE, 0, &cur, &max);
    }
    m0_kv("ns_per_16k_remap", "%llu", (unsigned long long)((m0_now_ns() - t0) / n));
    m0_unreserve_range(vm, n * M0_HOST_PAGE);

    /* An unrelated allocation never lands in the window. */
    int inside = 0;
    for (int i = 0; i < 64; i++) {
        void* p = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        if (p != MAP_FAILED) {
            inside |= (uint64_t)(uintptr_t)p >= win && (uint64_t)(uintptr_t)p < win + wsize;
            munmap(p, 1 << 20);
        }
    }
    m0_check("no_foreign_allocation_in_window", !inside);

    /* 8. Alternatives: anonymous memory shared by vm_remap, a shared file. */
    vm_address_t anon = 0;
    vm_allocate(mach_task_self(), &anon, 64 * MIB, VM_FLAGS_ANYWHERE);
    fill((volatile uint8_t*)anon, 64 * MIB, 0x77);
    struct m0_vm_info h0, h1;
    m0_vm_info(&h0);
    vm_address_t anon_view = 0;
    vm_prot_t cur, max;
    kr = vm_remap(mach_task_self(), &anon_view, 64 * MIB, 0, VM_FLAGS_ANYWHERE, mach_task_self(), anon, FALSE, &cur,
                  &max, VM_INHERIT_NONE);
    if (m0_check("anon_remap_view", kr == KERN_SUCCESS)) {
        int same = all_eq((volatile uint8_t*)anon_view, 64 * MIB, 0x77);
        m0_vm_info(&h1);
        fill((volatile uint8_t*)anon_view, MIB, 0x78);
        m0_check("anon_remap_coherent", same && all_eq((volatile uint8_t*)anon, MIB, 0x78) &&
                                            all_eq((volatile uint8_t*)anon + MIB, MIB, 0x77));
        m0_kv("anon_remap_footprint_delta_mib", "%lld (after reading 64 MiB through the view)",
              (long long)(fp_delta(&h0, &h1) / (int64_t)MIB));
        vm_deallocate(mach_task_self(), anon_view, 64 * MIB);
    }
    vm_deallocate(mach_task_self(), anon, 64 * MIB);

    char path[1024];
    const char* tmp = getenv("TMPDIR");
    snprintf(path, sizeof(path), "%s/m0-ram-XXXXXX", tmp ? tmp : "/tmp");
    int fd = mkstemp(path);
    if (fd >= 0) {
        unlink(path);
        uint64_t fsz = 64 * MIB;
        if (ftruncate(fd, (off_t)fsz) == 0) {
            volatile uint8_t* f1v = mmap(NULL, fsz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            volatile uint8_t* f2v = mmap(NULL, fsz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (f1v != MAP_FAILED && f2v != MAP_FAILED) {
                struct m0_vm_info k0, k1, k2;
                m0_vm_info(&k0);
                fill(f1v, fsz, 0x33);
                m0_vm_info(&k1);
                m0_check("file_views_coherent", all_eq(f2v, fsz, 0x33));
                m0_vm_info(&k2);
                m0_kv("file_footprint_delta_mib", "%lld after dirtying %llu MiB of a MAP_SHARED file, %lld more "
                      "after reading it through a second mapping",
                      (long long)(fp_delta(&k0, &k1) / (int64_t)MIB), (unsigned long long)(fsz / MIB),
                      (long long)(fp_delta(&k1, &k2) / (int64_t)MIB));
                munmap((void*)f1v, fsz);
                munmap((void*)f2v, fsz);
            }
        }
        close(fd);
    }

    vm_deallocate(mach_task_self(), (vm_address_t)B, (vm_size_t)ram);
    vm_deallocate(mach_task_self(), (vm_address_t)C, (vm_size_t)ram);
    mach_port_deallocate(mach_task_self(), entry);
    vm_deallocate(mach_task_self(), (vm_address_t)win, (vm_size_t)wsize);
    m0_kv("failures", "%d", m0_failures);
    return m0_failures ? 1 : 0;
}
