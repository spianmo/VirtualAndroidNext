/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The public headers compile as C11 and the API links from C: one page of
 * guest code (movz x0, #42; svc #0) runs through a profiling engine, and its
 * block shows up in the profile under its content hash.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "van/cpu_profile.h"
#include "van/engine.h"

static uint32_t c_page[VAN_GUEST_PAGE_SIZE / 4] __attribute__((aligned(4096)));

static int c_translate(void* ctx, uint64_t va, uint32_t access, van_page* page) {
    (void)ctx;
    (void)access;
    if (va != 0x200000) return -1;
    page->host = c_page;
    page->prot = VAN_PROT_READ | VAN_PROT_EXEC;
    return 0;
}

int van_test_c_api(void) {
    c_page[0] = 0xD2800540u; /* movz x0, #42 */
    c_page[1] = 0xD4000001u; /* svc #0 */
    van_engine_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.flags = VAN_ENGINE_F_PROFILE;
    van_engine* e = van_engine_create(&cfg);
    van_mmu_ops ops;
    memset(&ops, 0, sizeof ops);
    ops.translate = c_translate;
    van_aspace* as = van_aspace_create(e, &ops, NULL);
    van_cpu* c = van_cpu_create(e);
    van_cpu_set_aspace(c, as);
    van_cpu_state st;
    van_cpu_state_init(&st);
    st.pc = 0x200000;
    van_exit ex;
    const uint32_t kind = van_run(c, &st, 0, &ex);
    van_profile_entry pe;
    const size_t n = van_engine_profile_read(e, 0, &pe, 1);
    const van_precompiled_block none = {0, NULL, 0, 0, NULL, NULL};
    const int ok = kind == VAN_EXIT_SYSCALL && st.x[0] == 42 && ex.pc == 0x200008 &&
                   VAN_PROFILE_HWCAP == 0x32BFFFull && n == 1 && pe.count == 1 && pe.nwords == 2 &&
                   pe.hash == van_code_hash(c_page, 2) && van_engine_blocks_invalidated(e) == 0 &&
                   van_engine_register_precompiled(e, &none) == 0;
    van_engine_destroy(e);
    return ok;
}
