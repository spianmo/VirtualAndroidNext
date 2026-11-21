// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, probe `pages`: which host operations need 16 KiB granularity.
// Every call is made at a 4 KiB-aligned address that is not 16 KiB aligned
// (offset 0x1000 into a host page) and its result is reported, then the
// grouping rule for kernel mappings is checked: four guest frames that are
// consecutive from a 16 KiB-aligned offset of one RAM entry map as one host
// page; any other set of four cannot be one host mapping.
//
//   m0 pages
#include "m0.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <mach/vm_map.h>

#define G 0x1000ull /* guest page */

static void store_byte(void* p)
{
    *(volatile uint8_t*)p = 1;
}

static void report_rc(const char* key, int rc)
{
    if (rc == 0)
        m0_kv(key, "ok");
    else
        m0_kv(key, "errno %d (%s)", errno, strerror(errno));
}

int m0_probe_pages(int argc, char** argv)
{
    (void)argv;
    if (argc) {
        fprintf(stderr, "pages: no arguments\n");
        return 2;
    }
    m0_probe = "pages";
    m0_kv("vm_page_size", "%lu", (unsigned long)vm_page_size);
    m0_kv("getpagesize", "%d", getpagesize());

    uint64_t win = 0;
    if (!m0_check("reserve", m0_reserve(&win, 64 * M0_HOST_PAGE, 0, M0_HOST_PAGE - 1) == KERN_SUCCESS))
        return 1;
    mach_port_t entry;
    if (!m0_check("entry", m0_make_entry(64 * M0_HOST_PAGE, &entry) == KERN_SUCCESS))
        return 1;
    uint64_t ram = 0;
    m0_map_entry(&ram, 64 * M0_HOST_PAGE, entry, 0, 0, VM_PROT_READ | VM_PROT_WRITE);
    /* Each 4 KiB guest frame holds its frame number in its first word. */
    for (uint64_t f = 0; f < 64 * M0_HOST_PAGE / G; f++)
        *(volatile uint64_t*)(uintptr_t)(ram + f * G) = 0xf000 + f;

    /* 1. Operations at 4 KiB granularity, at host page offset 0x1000. */
    uint64_t rw = win;
    m0_map_entry(&rw, 4 * M0_HOST_PAGE, entry, 0, 1, VM_PROT_READ | VM_PROT_WRITE);
    report_rc("mprotect_4k_at_offset_0x1000", mprotect((void*)(uintptr_t)(rw + G), G, PROT_READ));
    report_rc("mprotect_4k_at_host_page_start", mprotect((void*)(uintptr_t)(rw + M0_HOST_PAGE), G, PROT_READ));
    struct m0_fault f;
    m0_guard(store_byte, (void*)(uintptr_t)(rw + M0_HOST_PAGE + 3 * G), &f);
    m0_kv("mprotect_4k_covers_whole_host_page", "%s", f.faulted ? "yes (store 12 KiB further faulted)" : "no");
    mprotect((void*)(uintptr_t)(rw + M0_HOST_PAGE), M0_HOST_PAGE, PROT_READ | PROT_WRITE);

    void* m = mmap((void*)(uintptr_t)(rw + G), G, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_PRIVATE | MAP_ANON, -1, 0);
    if (m == MAP_FAILED)
        m0_kv("mmap_fixed_4k_at_offset_0x1000", "errno %d (%s)", errno, strerror(errno));
    else
        m0_kv("mmap_fixed_4k_at_offset_0x1000", "mapped at %p", m);
    report_rc("munmap_4k_at_offset_0x1000", munmap((void*)(uintptr_t)(rw + 2 * M0_HOST_PAGE + G), G));
    report_rc("madvise_free_reusable_4k", madvise((void*)(uintptr_t)(rw + 3 * M0_HOST_PAGE + G), G,
                                                  MADV_FREE_REUSABLE));

    vm_address_t at = (vm_address_t)(win + 8 * M0_HOST_PAGE + G);
    kern_return_t kr = vm_allocate(mach_task_self(), &at, G, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE);
    m0_kv("vm_allocate_fixed_4k_at_offset_0x1000", "%s (address %#llx)", m0_kr(kr), (unsigned long long)at);

    at = (vm_address_t)(win + 12 * M0_HOST_PAGE + G);
    kr = vm_map(mach_task_self(), &at, G, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, entry, 3 * G, FALSE,
                   VM_PROT_READ, VM_PROT_READ, VM_INHERIT_NONE);
    m0_kv("vm_map_entry_4k_offset_0x3000_at_0x1000", "%s", m0_kr(kr));
    if (kr == KERN_SUCCESS) {
        struct m0_region r;
        m0_region(at, &r);
        m0_kv("vm_map_entry_4k_result", "region %#llx+%#llx reads frame %#llx at the requested address",
              (unsigned long long)r.start, (unsigned long long)r.size,
              (unsigned long long)(*(volatile uint64_t*)(uintptr_t)(win + 12 * M0_HOST_PAGE + G) - 0xf000));
    }

    at = (vm_address_t)(win + 16 * M0_HOST_PAGE + G);
    vm_prot_t cur, max;
    kr = vm_remap(mach_task_self(), &at, G, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
                  (vm_address_t)(ram + 3 * G), FALSE, &cur, &max, VM_INHERIT_NONE);
    m0_kv("vm_remap_4k_src_0x3000_to_0x1000", "%s (address %#llx)", m0_kr(kr), (unsigned long long)at);
    if (kr == KERN_SUCCESS) {
        uint64_t got = *(volatile uint64_t*)(uintptr_t)(win + 16 * M0_HOST_PAGE + G) - 0xf000;
        m0_kv("vm_remap_4k_result", "the requested address reads frame %#llx (wanted 3)", (unsigned long long)got);
    }
    at = (vm_address_t)(win + 20 * M0_HOST_PAGE);
    kr = vm_remap(mach_task_self(), &at, G, 0, VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE | VM_FLAGS_RETURN_DATA_ADDR,
                  mach_task_self(), (vm_address_t)(ram + 3 * G), FALSE, &cur, &max, VM_INHERIT_NONE);
    m0_kv("vm_remap_return_data_addr_4k", "%s (data address %#llx = window page 20 + %#llx)", m0_kr(kr),
          (unsigned long long)at, (unsigned long long)(at - (win + 20 * M0_HOST_PAGE)));

    /* 2. The grouping rule: frames 4..7 (16 KiB aligned) as one kernel mapping. */
    uint64_t v = win + 32 * M0_HOST_PAGE;
    kr = m0_map_entry(&v, M0_HOST_PAGE, entry, 4 * G, 1, VM_PROT_READ | VM_PROT_WRITE);
    int ok = kr == KERN_SUCCESS;
    for (uint64_t k = 0; ok && k < 4; k++)
        ok &= *(volatile uint64_t*)(uintptr_t)(v + k * G) == 0xf000 + 4 + k;
    m0_check("aligned_group_maps_as_one_host_page", ok);
    *(volatile uint64_t*)(uintptr_t)(v + 2 * G + 8) = 0xabcd;
    m0_check("aligned_group_alias_coherent", *(volatile uint64_t*)(uintptr_t)(ram + 6 * G + 8) == 0xabcd);
    v = win + 36 * M0_HOST_PAGE;
    kr = m0_map_entry(&v, M0_HOST_PAGE, entry, 5 * G, 1, VM_PROT_READ | VM_PROT_WRITE);
    m0_kv("unaligned_group_frames_5_8", "%s", m0_kr(kr));
    if (kr == KERN_SUCCESS)
        m0_kv("unaligned_group_reads", "frame %#llx at the first 4 KiB (wanted 5)",
              (unsigned long long)(*(volatile uint64_t*)(uintptr_t)v - 0xf000));
    m0_check("unaligned_group_is_not_one_mapping",
             kr != KERN_SUCCESS || *(volatile uint64_t*)(uintptr_t)v != 0xf000 + 5);

    m0_unreserve_range(win, 64 * M0_HOST_PAGE);
    vm_deallocate(mach_task_self(), (vm_address_t)win, 64 * M0_HOST_PAGE);
    vm_deallocate(mach_task_self(), (vm_address_t)ram, 64 * M0_HOST_PAGE);
    mach_port_deallocate(mach_task_self(), entry);
    m0_kv("failures", "%d", m0_failures);
    return m0_failures ? 1 : 0;
}
