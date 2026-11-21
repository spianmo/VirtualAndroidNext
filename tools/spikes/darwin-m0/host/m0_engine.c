// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0, `m0_engine`: 4 KiB guest pages on 16 KiB host pages through the
// engine's software MMU. Guest pages are backed by 4 KiB frames of a RAM
// memory entry at offsets that are not 16 KiB aligned and not in guest
// order (code in the last quarter of a host page, two data pages swapped
// inside one host page), and a load crosses from one guest page to the next.
// The engine needs no host mapping per guest page, so the host page size
// never shows.
#include "m0.h"

#include <stdio.h>
#include <string.h>

#include <van/engine.h>

#define G 0x1000ull

struct gmap {
    uint64_t va, off;
    uint32_t prot;
};

struct ctx {
    uint64_t ram;
    const struct gmap* map;
    int n;
    uint64_t translations;
};

static int translate(void* c, uint64_t va, uint32_t access, van_page* page)
{
    struct ctx* x = c;
    (void)access;
    x->translations++;
    for (int i = 0; i < x->n; i++)
        if (x->map[i].va == va) {
            page->host = (void*)(uintptr_t)(x->ram + x->map[i].off);
            page->prot = x->map[i].prot;
            return 0;
        }
    return -1;
}

int main(void)
{
    m0_probe = "engine";
    mach_port_t entry;
    uint64_t ram = 0;
    if (!m0_check("entry", m0_make_entry(4 * M0_HOST_PAGE, &entry) == KERN_SUCCESS &&
                               m0_map_entry(&ram, 4 * M0_HOST_PAGE, entry, 0, 0,
                                            VM_PROT_READ | VM_PROT_WRITE) == KERN_SUCCESS))
        return 1;
    static const struct gmap map[] = {
        {0x10000, 0x7000, VAN_PROT_READ | VAN_PROT_EXEC},  /* host page 1, last quarter */
        {0x20000, 0x1000, VAN_PROT_READ | VAN_PROT_WRITE}, /* host page 0, second quarter */
        {0x21000, 0x0000, VAN_PROT_READ | VAN_PROT_WRITE}, /* host page 0, first quarter */
        {0x22000, 0x6000, VAN_PROT_READ | VAN_PROT_WRITE}, /* host page 1, third quarter */
    };
    struct ctx x = {.ram = ram, .map = map, .n = 4};
    static const uint32_t code[] = {
        0xf9400001u, /* ldr x1, [x0]       x0 = 0x20ffc: crosses into 0x21000 */
        0x91000421u, /* add x1, x1, #1 */
        0xf9000401u, /* str x1, [x0, #8]   0x21004 */
        0xb9400062u, /* ldr w2, [x3]       x3 = 0x22000 */
        0xd4000001u, /* svc #0 */
        0xf94000a4u, /* ldr x4, [x5]       x5 = 0x23000: unmapped */
    };
    memcpy((void*)(uintptr_t)(ram + 0x7000), code, sizeof(code));
    uint32_t lo = 0x55667788u, hi = 0x11223344u, w = 0xc0ffee42u;
    memcpy((void*)(uintptr_t)(ram + 0x1000 + 0xffc), &lo, 4);
    memcpy((void*)(uintptr_t)(ram + 0x0000), &hi, 4);
    memcpy((void*)(uintptr_t)(ram + 0x6000), &w, 4);

    van_engine* e = van_engine_create(NULL);
    van_mmu_ops ops = {.translate = translate};
    van_aspace* as = van_aspace_create(e, &ops, &x);
    van_cpu* c = van_cpu_create(e);
    van_cpu_set_aspace(c, as);
    van_cpu_state st;
    van_cpu_state_init(&st);
    st.pc = 0x10000;
    st.x[0] = 0x20ffc;
    st.x[3] = 0x22000;
    st.x[5] = 0x23000;
    van_exit ex;
    uint32_t k = van_run(c, &st, 0, &ex);
    m0_check("exit_syscall", k == VAN_EXIT_SYSCALL && st.pc == 0x10014);
    m0_check("page_crossing_load", st.x[1] == 0x1122334455667789ull);
    uint64_t stored = 0;
    memcpy(&stored, (void*)(uintptr_t)(ram + 0x0004), 8);
    m0_check("store_to_second_quarter_frame", stored == 0x1122334455667789ull);
    m0_check("load_from_other_host_page", st.x[2] == 0xc0ffee42u);
    k = van_run(c, &st, 0, &ex);
    m0_check("unmapped_guest_page_faults", k == VAN_EXIT_PAGE_FAULT && ex.fault_addr == 0x23000 &&
                                                ex.fault == VAN_FAULT_TRANSLATION && st.pc == 0x10014);
    m0_kv("translations", "%llu", (unsigned long long)x.translations);
    van_cpu_set_aspace(c, NULL);
    van_cpu_destroy(c);
    van_aspace_destroy(as);
    van_engine_destroy(e);
    vm_deallocate(mach_task_self(), (vm_address_t)ram, 4 * M0_HOST_PAGE);
    mach_port_deallocate(mach_task_self(), entry);
    m0_kv("failures", "%d", m0_failures);
    return m0_failures ? 1 : 0;
}
