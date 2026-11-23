// SPDX-License-Identifier: GPL-2.0-or-later
//
// Software MMU: TLB hits and fills, page crossing, permission faults, TBI,
// alignment, invalidation and address-space switches.
#include <atomic>
#include <cstring>
#include <memory>
#include <thread>

#include "check.h"
#include "guest.h"

using namespace a64;
using testenv::Guest;

namespace {
constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kData = 0x10000000;
}  // namespace

TEST(tlb_hits_after_one_fill) {
    Guest g;
    g.map(kData);
    g.wr64(kData + 0x40, 0x55);
    std::vector<uint32_t> c;
    li(c, 1, kData);
    for (int i = 0; i < 16; ++i) {
        c.push_back(ldr_u(3, 2, 1, 0x40));
        c.push_back(addi(2, 2, 1));
        c.push_back(str_u(3, 2, 1, 0x48 + 8 * (i % 4)));
    }
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 0x56);
    CHECK_EQ(g.rd64(kData + 0x48), 0x56);
    const van_stats s = g.stats();
    CHECK_EQ(s.tlb_fills, 1);  // one RW page fills both TLBs at once
    CHECK_EQ(s.slow_accesses, 1);
}

TEST(tlb_page_crossing) {
    Guest g;
    uint8_t* p0 = g.map(kData);
    uint8_t* p1 = g.map(kData + 0x1000);
    for (int i = 0; i < 4; ++i) p0[0xffc + i] = uint8_t(0x10 + i);
    for (int i = 0; i < 8; ++i) p1[i] = uint8_t(0x80 + i);
    std::vector<uint32_t> c;
    li(c, 1, kData + 0xffc);
    c.push_back(ldr_u(3, 2, 1, 0));           // crosses
    c.push_back(movn(3, 0));                  // x3 = ~0
    c.push_back(stur(3, 3, 1, 2));            // crosses at 0xffe
    c.push_back(ldp_x(4, 5, 1, -8));          // 0xff4..0x1003 crosses
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 0x83828180'13121110ull);
    CHECK_EQ(p0[0xffd], 0x11);
    CHECK_EQ(p0[0xffe], 0xff);
    CHECK_EQ(p0[0xfff], 0xff);
    for (int i = 0; i < 6; ++i) CHECK_EQ(p1[i], 0xff);
    CHECK_EQ(p1[6], 0x86);
    CHECK(g.stats().slow_accesses >= 3);
}

TEST(tlb_crossing_into_unmapped_writes_nothing) {
    Guest g;
    uint8_t* p0 = g.map(kData);
    std::memset(p0 + 0xff0, 0xaa, 16);
    std::vector<uint32_t> c;
    li(c, 1, (0x3cull << 56) | (kData + 0xffc));  // tagged
    c.push_back(movn(2, 0));
    c.push_back(str_u(3, 2, 1, 0));
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.pc, kCode + 4 * (c.size() - 2));
    CHECK_EQ(g.ex.access, VAN_ACCESS_WRITE);
    CHECK_EQ(g.ex.fault, VAN_FAULT_TRANSLATION);
    CHECK_EQ(g.ex.fault_addr, (0x3cull << 56) | (kData + 0x1000));
    CHECK_EQ(g.ex.esr >> 26, 0x24);
    CHECK((g.ex.esr >> 6) & 1);  // WnR
    for (int i = 0; i < 4; ++i) CHECK_EQ(p0[0xffc + i], 0xaa);
}

TEST(tlb_permission_faults) {
    Guest g;
    g.map(kData, VAN_PROT_READ);
    g.wr64(kData, 77);
    g.map(kData + 0x1000, VAN_PROT_WRITE);
    std::vector<uint32_t> c;
    li(c, 1, kData);
    c.push_back(ldr_u(3, 2, 1, 0));   // ok
    c.push_back(str_u(3, 2, 1, 8));   // read-only page
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.st.x[2], 77);
    CHECK_EQ(g.ex.fault, VAN_FAULT_PERMISSION);
    CHECK_EQ(g.ex.access, VAN_ACCESS_WRITE);
    CHECK_EQ(g.ex.fault_addr, kData + 8);
    CHECK_EQ(g.ex.esr & 0x3f, 0x0f);
    std::vector<uint32_t> d;
    li(d, 1, kData + 0x1000);
    d.push_back(str_u(3, 1, 1, 0));   // ok: write-only page
    d.push_back(ldr_u(3, 2, 1, 0));   // not readable
    d.push_back(svc(0));
    g.load(kCode + 0x100, d);
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.access, VAN_ACCESS_READ);
    CHECK_EQ(g.ex.fault, VAN_FAULT_PERMISSION);
    CHECK_EQ(g.rd64(kData + 0x1000), kData + 0x1000);
}

TEST(tbi_ignores_the_top_byte) {
    Guest g;
    g.map(kData);
    g.wr64(kData + 0x20, 0xabcdef);
    std::vector<uint32_t> c;
    li(c, 1, kData);
    li(c, 4, (0xf1ull << 56) | kData);
    li(c, 5, (0x0eull << 56) | kData);
    c.push_back(ldr_u(3, 2, 1, 0x20));
    c.push_back(ldr_u(3, 3, 4, 0x20));
    c.push_back(str_u(3, 3, 5, 0x28));
    c.push_back(0xf84104a6u);  // ldr x6, [x5], #16  (post-index keeps the tag)
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 0xabcdef);
    CHECK_EQ(g.st.x[3], 0xabcdef);
    CHECK_EQ(g.rd64(kData + 0x28), 0xabcdef);
    CHECK_EQ(g.st.x[5], (0x0eull << 56) | (kData + 16));
    CHECK_EQ(g.stats().tlb_fills, 1);
}

TEST(ordered_alignment_fault) {
    Guest g;
    g.map(kData);
    std::vector<uint32_t> c;
    li(c, 1, kData + 0x104);
    c.push_back(ldar(2, 2, 1));  // aligned word: ok
    c.push_back(ldar(3, 3, 1));  // misaligned doubleword
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_ALIGNMENT);
    CHECK_EQ(g.ex.pc, kCode + 4 * (c.size() - 2));
    CHECK_EQ(g.ex.fault_addr, kData + 0x104);
    CHECK_EQ(g.ex.esr & 0x3f, 0x21);
}

TEST(invalidate_range_and_remap) {
    Guest g;
    uint8_t* a = g.map(kData);
    std::memset(a, 0x11, 16);
    std::vector<uint32_t> c;
    li(c, 1, kData);
    c.push_back(ldr_u(0, 2, 1, 0));
    c.push_back(svc(0));
    g.load(kCode, c);
    g.run(kCode);
    CHECK_EQ(g.st.x[2], 0x11);
    // The embedder remaps the page; without an invalidation the TLB keeps
    // the old translation, after it the new one is used.
    uint8_t* b = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(b, 0x22, 4096);
    g.owned.push_back(b);
    g.pages[kData] = {b, VAN_PROT_READ | VAN_PROT_WRITE};
    g.run(kCode);
    CHECK_EQ(g.st.x[2], 0x11);
    van_aspace_invalidate(g.as, kData, 1);
    g.run(kCode);
    CHECK_EQ(g.st.x[2], 0x22);
    // Unmapping then reports a fault.
    g.pages.erase(kData);
    van_aspace_invalidate(g.as, kData, 4096);
    CHECK_EQ(g.run(kCode), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.fault_addr, kData);
}

TEST(aspace_switch_flushes_tlb) {
    Guest g;
    g.map(kData);
    g.wr64(kData, 1);
    std::vector<uint32_t> c;
    li(c, 1, kData);
    c.push_back(ldr_u(3, 2, 1, 0));
    c.push_back(svc(0));
    g.load(kCode, c);
    g.run(kCode);
    CHECK_EQ(g.st.x[2], 1);
    // Second address space with the same code and a different data page.
    Guest h;
    h.load(kCode, c);
    h.map(kData);
    h.wr64(kData, 2);
    const van_mmu_ops ops{&Guest::translate};
    van_aspace* as2 = van_aspace_create(g.e, &ops, &h);
    van_cpu_set_aspace(g.c, as2);
    g.run(kCode);
    CHECK_EQ(g.st.x[2], 2);
    van_cpu_set_aspace(g.c, g.as);
    g.run(kCode);
    CHECK_EQ(g.st.x[2], 1);
    van_cpu_set_aspace(g.c, nullptr);
    van_aspace_destroy(as2);
}

TEST(tlb_banks_across_switches) {
    // A vCPU keeps the TLBs of the last four address spaces it selected:
    // switching back fills nothing; a fifth space takes the least recently
    // used bank; a range flush of a space it is not running drops that
    // space's entries; a flush of a whole space drops the other banks too.
    std::vector<uint32_t> c;
    li(c, 1, kData);
    c.push_back(ldr_u(3, 2, 1, 0));
    c.push_back(svc(0));
    Guest g;
    std::unique_ptr<Guest> hosts[5];
    van_aspace* as[5];
    const van_mmu_ops ops{&Guest::translate};
    for (int i = 0; i < 5; ++i) {
        hosts[i] = std::make_unique<Guest>();
        hosts[i]->load(kCode, c);
        hosts[i]->map(kData);
        hosts[i]->wr64(kData, uint64_t(10 + i));
        as[i] = van_aspace_create(g.e, &ops, hosts[i].get());
    }
    auto run_in = [&](int i) {
        van_cpu_set_aspace(g.c, as[i]);
        g.run(kCode);
        CHECK_EQ(g.st.x[2], uint64_t(10 + i));
        return g.stats().tlb_fills;
    };
    uint64_t f = 0;
    for (int i = 0; i < 4; ++i) f = run_in(i);
    CHECK_EQ(f, 4);
    for (int i = 0; i < 4; ++i) CHECK_EQ(run_in(i), f);  // kept
    f = run_in(4);                                        // takes space 0's bank
    CHECK_EQ(f, 5);
    CHECK_EQ(run_in(0), f + 1);  // refilled, takes space 1's bank
    f += 1;
    CHECK_EQ(run_in(2), f);
    // the data page of space 3 (not selected) changes: its flush drops it
    hosts[3]->wr64(kData, 99);
    uint8_t* fresh = hosts[3]->map(kData);
    std::memset(fresh, 0, 4096);
    hosts[3]->wr64(kData, 13);
    van_aspace_flush_tlb(as[3], kData, 4096);
    CHECK_EQ(run_in(3), f + 1);
    f += 1;
    // a whole-space flush of space 2 (selected) drops space 3's bank too
    van_cpu_set_aspace(g.c, as[2]);
    van_aspace_flush_tlb(as[2], 0, UINT64_MAX);
    CHECK_EQ(run_in(2), f + 1);
    CHECK_EQ(run_in(3), f + 2);
    CHECK(g.stats().tlb_bank_misses >= 6);
    van_cpu_set_aspace(g.c, nullptr);
    for (van_aspace* a : as) van_aspace_destroy(a);
}

TEST(whole_space_flush_drops_the_selected_bank_of_another_space) {
    // The kernel's device-memory rule: after the runtime unmaps device
    // memory (no page table change) the next run flushes the whole space it
    // is about to run while the vCPU still has the previous one selected,
    // then selects it. The previous space's bank must not survive that
    // flush: its entries point at the unmapped host memory.
    std::vector<uint32_t> c;
    li(c, 1, kData);
    c.push_back(ldr_u(3, 2, 1, 0));
    c.push_back(svc(0));
    Guest a;
    a.load(kCode, c);
    uint8_t* old_page = a.map(kData);
    a.wr64(kData, 0x1111);
    Guest bh;
    bh.load(kCode, c);
    bh.map(kData);
    bh.wr64(kData, 0x2222);
    const van_mmu_ops ops{&Guest::translate};
    van_aspace* b = van_aspace_create(a.e, &ops, &bh);
    auto remap_a = [&](uint64_t v) {  // a.map() keeps the old page alive
        uint8_t* fresh = a.map(kData);
        std::memset(fresh, 0, 4096);
        a.wr64(kData, v);
        std::memset(old_page, 0xee, 8);
        old_page = fresh;
    };

    CHECK_EQ(a.run(kCode), VAN_EXIT_SYSCALL);  // A selected, its bank filled
    CHECK_EQ(a.st.x[2], 0x1111);
    remap_a(0x3333);
    van_aspace_flush_tlb(b, 0, UINT64_MAX);  // A still selected
    van_cpu_set_aspace(a.c, b);
    CHECK_EQ(a.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(a.st.x[2], 0x2222);
    const uint64_t f = a.stats().tlb_fills;
    van_cpu_set_aspace(a.c, a.as);
    CHECK_EQ(a.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(a.st.x[2], 0x3333);  // filled again, not the old host page
    CHECK_EQ(a.stats().tlb_fills, f + 1);

    // The same flush while A stays selected and runs again: dropped at the
    // next run.
    remap_a(0x4444);
    van_aspace_flush_tlb(b, 0, UINT64_MAX);
    CHECK_EQ(a.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(a.st.x[2], 0x4444);
    CHECK_EQ(a.stats().tlb_fills, f + 2);

    // An invalidation of all of B does the same.
    remap_a(0x5555);
    van_aspace_invalidate_all(b);
    van_cpu_set_aspace(a.c, b);
    CHECK_EQ(a.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(a.st.x[2], 0x2222);
    van_cpu_set_aspace(a.c, a.as);
    CHECK_EQ(a.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(a.st.x[2], 0x5555);

    // Without a flush the bank is kept: switching back fills nothing.
    const uint64_t g = a.stats().tlb_fills;
    van_cpu_set_aspace(a.c, b);
    a.run(kCode);
    van_cpu_set_aspace(a.c, a.as);
    a.run(kCode);
    CHECK_EQ(a.stats().tlb_fills, g);
    van_cpu_set_aspace(a.c, nullptr);
    van_aspace_destroy(b);
}

TEST(dc_zva_zeroes_a_block) {
    Guest g;
    uint8_t* p = g.map(kData);
    std::memset(p, 0x5a, 4096);
    g.map(kData + 0x1000, VAN_PROT_READ);
    std::vector<uint32_t> c;
    li(c, 1, (0x77ull << 56) | (kData + 0x87));  // tagged, inside the block at 0x80
    c.push_back(dc_zva(1));
    li(c, 2, kData + 0x1010);
    c.push_back(dc_zva(2));  // read-only page
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.fault, VAN_FAULT_PERMISSION);
    CHECK_EQ(g.ex.access, VAN_ACCESS_WRITE);
    CHECK_EQ(p[0x7f], 0x5a);
    for (int i = 0x80; i < 0xc0; ++i) CHECK_EQ(p[i], 0);
    CHECK_EQ(p[0xc0], 0x5a);
}

TEST(invalidate_saturates_long_ranges) {
    // A length past the top of the address space is cut there: (0, ~0) is
    // everything, (va, ~0) everything from va's page up.
    Guest g;
    g.map(kData);
    g.wr64(kData, 5);
    std::vector<uint32_t> c = {movz(0, 1)};
    li(c, 1, kData);
    c.push_back(ldr_u(3, 2, 1, 0));
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 1);
    CHECK_EQ(g.st.x[2], 5);
    g.code(kCode, {movz(0, 2)});
    uint8_t* d2 = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(d2, 0, 4096);
    d2[0] = 6;
    g.owned.push_back(d2);
    g.pages[kData] = {d2, VAN_PROT_READ | VAN_PROT_WRITE};
    van_aspace_invalidate(g.as, 0, ~0ull);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 2);
    CHECK_EQ(g.st.x[2], 6);
    g.code(kCode, {movz(0, 3)});
    van_aspace_invalidate(g.as, (0x12ull << 56) | (kCode + 0x10), ~0ull - 5);  // tagged, from inside the page
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 3);
    // A range above the code leaves it cached.
    g.code(kCode, {movz(0, 4)});
    van_aspace_invalidate(g.as, kCode + 0x1000, ~0ull);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 3);
}

TEST(flush_tlb_keeps_translations_of_the_same_page) {
    Guest g;
    g.map(kData);
    g.wr64(kData, 7);
    std::vector<uint32_t> c = {movz(0, 1)};
    li(c, 1, kData);
    c.push_back(ldr_u(3, 2, 1, 0));
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    const uint64_t translated = g.stats().blocks_translated;
    // Data remapped, code page unchanged: the data access sees the new page,
    // the code is verified with one EXEC translation and not retranslated.
    uint8_t* d2 = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(d2, 0, 4096);
    d2[0] = 8;
    g.owned.push_back(d2);
    g.pages[kData] = {d2, VAN_PROT_READ | VAN_PROT_WRITE};
    van_aspace_flush_tlb(g.as, 0, ~0ull);
    const uint64_t calls = g.translate_calls;
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 8);
    CHECK_EQ(g.stats().blocks_translated, translated);
    CHECK_EQ(g.translate_calls, calls + 2);  // the code check and the data fill
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.translate_calls, calls + 2);
    // The code page now maps another host page: its translations go.
    uint8_t* c2 = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memcpy(c2, g.host(kCode), 4096);
    const uint32_t m9 = movz(0, 9);
    std::memcpy(c2, &m9, 4);
    g.owned.push_back(c2);
    g.pages[kCode] = {c2, VAN_PROT_READ | VAN_PROT_EXEC};
    van_aspace_flush_tlb(g.as, kCode, 4);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 9);
    CHECK(g.stats().blocks_translated > translated);
    // Execute permission withdrawn: an instruction abort.
    g.pages[kCode] = {c2, VAN_PROT_READ};
    van_aspace_flush_tlb(g.as, kCode, 4096);
    CHECK_EQ(g.run(kCode), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.access, VAN_ACCESS_EXEC);
    CHECK_EQ(g.ex.fault, VAN_FAULT_PERMISSION);
}

TEST(cpu_flush_tlb_drops_one_vcpus_entries) {
    // Two vCPUs on one address space: van_cpu_flush_tlb() of one drops its
    // own entries (its next access sees the new page) and keeps the
    // other's and the translations.
    Guest g;
    g.map(kData);
    g.wr64(kData, 7);
    std::vector<uint32_t> c = {movz(0, 1)};
    li(c, 1, kData);
    c.push_back(ldr_u(3, 2, 1, 0));
    c.push_back(svc(0));
    g.load(kCode, c);
    van_cpu* c2 = van_cpu_create(g.e);
    van_cpu_set_aspace(c2, g.as);
    van_cpu_state st2{};
    van_cpu_state_init(&st2);
    st2.pc = kCode;
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(van_run(c2, &st2, 0, nullptr), VAN_EXIT_SYSCALL);
    CHECK_EQ(st2.x[2], 7);
    const uint64_t translated = g.stats().blocks_translated;
    uint8_t* d2 = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(d2, 0, 4096);
    d2[0] = 8;
    g.owned.push_back(d2);
    g.pages[kData] = {d2, VAN_PROT_READ | VAN_PROT_WRITE};
    van_cpu_flush_tlb(g.c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 8);
    st2.pc = kCode;
    CHECK_EQ(van_run(c2, &st2, 0, nullptr), VAN_EXIT_SYSCALL);
    CHECK_EQ(st2.x[2], 7);  // the other vCPU's entry stays
    CHECK_EQ(g.stats().blocks_translated, translated);
    van_cpu_flush_tlb(c2);
    st2.pc = kCode;
    CHECK_EQ(van_run(c2, &st2, 0, nullptr), VAN_EXIT_SYSCALL);
    CHECK_EQ(st2.x[2], 8);
    van_cpu_destroy(c2);
}

TEST(tlb_banks_compose_with_shootdowns_and_per_vcpu_flushes) {
    // The SMP kernel's use of TLB banks: three vCPUs of one engine, three
    // address spaces, every vCPU keeping a bank of every space. Flushes of
    // a space while other vCPUs run other spaces (the shootdown stops only
    // the vCPUs running the flushed space) must drop that space's entries
    // in every bank, kept or selected; a vCPU's own flush for device memory
    // (van_cpu_flush_tlb) must drop its entries of every space it keeps a
    // bank of. Afterwards every vCPU runs every space and must see the
    // mappings as they are now.
    constexpr int kN = 3;
    std::vector<uint32_t> code;
    li(code, 1, kData);
    code.push_back(ldr_u(3, 2, 1, 0));
    code.push_back(svc(0));
    Guest g;
    std::unique_ptr<Guest> hosts[kN];
    van_aspace* as[kN];
    van_cpu* cpu[kN];
    uint8_t* page[kN];
    const van_mmu_ops ops{&Guest::translate};
    for (int i = 0; i < kN; ++i) {
        hosts[i] = std::make_unique<Guest>();
        hosts[i]->load(kCode, code);
        page[i] = hosts[i]->map(kData);
        hosts[i]->wr64(kData, uint64_t(10 + i));
        as[i] = van_aspace_create(g.e, &ops, hosts[i].get());
        cpu[i] = i == 0 ? g.c : van_cpu_create(g.e);
    }
    // the value space j's data page holds now
    uint64_t want[kN] = {10, 11, 12};
    // a new host page for space j's data, the old one overwritten (as a
    // freed page would be)
    auto remap = [&](int j, uint64_t v) {
        uint8_t* fresh = hosts[j]->map(kData);
        std::memset(page[j], 0xee, 8);
        page[j] = fresh;
        hosts[j]->wr64(kData, v);
        want[j] = v;
    };
    van_cpu_state st[kN];
    auto run = [&](int i, int j) {
        van_cpu_set_aspace(cpu[i], as[j]);
        van_cpu_state_init(&st[i]);
        st[i].pc = kCode;
        return van_run(cpu[i], &st[i], 0, nullptr) == VAN_EXIT_SYSCALL ? st[i].x[2] : ~0ull;
    };
    auto check_all = [&] {
        for (int i = 0; i < kN; ++i)
            for (int j = 0; j < kN; ++j) CHECK_EQ(run(i, j), want[j]);
    };
    check_all();  // every vCPU keeps a filled bank of every space

    // vCPU i runs space i on its own thread until stop[i]; every load must
    // read the value space i holds
    std::atomic<bool> stop[kN] = {};
    std::atomic<uint64_t> runs[kN] = {}, bad[kN] = {};
    auto runner = [&](int i) {
        van_cpu_set_aspace(cpu[i], as[i]);
        van_cpu_state s{};
        const uint64_t expect = want[i];
        while (!stop[i].load(std::memory_order_acquire)) {
            van_cpu_state_init(&s);
            s.pc = kCode;
            if (van_run(cpu[i], &s, 0, nullptr) != VAN_EXIT_SYSCALL || s.x[2] != expect)
                bad[i].fetch_add(1, std::memory_order_relaxed);
            runs[i].fetch_add(1, std::memory_order_release);
        }
    };
    auto wait_runs = [&](int i, uint64_t above) {
        for (int k = 0; k < 20000 && runs[i].load(std::memory_order_acquire) <= above; ++k)
            std::this_thread::sleep_for(std::chrono::microseconds(100));
        CHECK(runs[i].load(std::memory_order_acquire) > above);
    };

    // Space 2 is selected by vCPU 2 only, which is stopped; vCPUs 0 and 1
    // run spaces 0 and 1 and keep banks of space 2. A range flush and then
    // a flush of all of space 2 while they run.
    std::thread t0(runner, 0), t1(runner, 1);
    van_cpu_set_aspace(cpu[2], as[2]);
    wait_runs(0, 0);
    wait_runs(1, 0);
    remap(2, 52);
    van_aspace_flush_tlb(as[2], kData, 4096);
    wait_runs(0, runs[0].load());
    remap(2, 62);
    van_aspace_flush_tlb(as[2], 0, UINT64_MAX);
    wait_runs(0, runs[0].load());
    wait_runs(1, runs[1].load());

    // vCPU 1 stops and selects space 2; space 1 is now selected by no vCPU
    // and kept by all three; it is flushed whole while vCPU 0 runs space 0
    stop[1].store(true, std::memory_order_release);
    t1.join();
    van_cpu_set_aspace(cpu[1], as[2]);
    remap(1, 51);
    van_aspace_flush_tlb(as[1], 0, UINT64_MAX);
    const uint64_t r0 = runs[0].load();
    wait_runs(0, r0);
    stop[0].store(true, std::memory_order_release);
    t0.join();
    for (int i = 0; i < 2; ++i) CHECK_EQ(bad[i].load(), 0);
    check_all();

    // Device memory unmapped without a page table change: no space is
    // flushed, each vCPU drops its own entries (between its runs) and must
    // see the new pages in every space, not only the one it has selected.
    for (int j = 0; j < kN; ++j) {
        van_cpu_set_aspace(cpu[j], as[j]);
        remap(j, uint64_t(70 + j));
    }
    for (int i = 0; i < kN; ++i) van_cpu_flush_tlb(cpu[i]);
    check_all();

    for (int i = 0; i < kN; ++i) {
        van_cpu_set_aspace(cpu[i], nullptr);
        if (i) van_cpu_destroy(cpu[i]);
    }
    for (van_aspace* a : as) van_aspace_destroy(a);
}

TEST(deferred_flush_leaves_each_bank_to_its_vcpu) {
    // A shootdown that leaves the banks of the vCPUs not running the space
    // to their owners (van_aspace_flush_tlb_deferred, then
    // van_cpu_flush_tlb_range on each vCPU before it runs the space
    // again): until then a vCPU's bank keeps its entries; afterwards it
    // sees the new mapping. Another space's banks are not touched, a
    // remapped code page is translated again, and a flush of everything
    // reaches every entry of the space.
    std::vector<uint32_t> code;
    li(code, 1, kData);
    code.push_back(ldr_u(3, 2, 1, 0));
    code.push_back(svc(0));
    Guest g;
    Guest other;
    g.load(kCode, code);
    g.map(kData);
    g.wr64(kData, 1);
    other.load(kCode, code);
    other.map(kData);
    other.wr64(kData, 100);
    const van_mmu_ops ops{&Guest::translate};
    van_aspace* as2 = van_aspace_create(g.e, &ops, &other);
    van_cpu* c2 = van_cpu_create(g.e);
    van_cpu_state st2{};
    auto run2 = [&](van_aspace* as) {
        van_cpu_set_aspace(c2, as);
        van_cpu_state_init(&st2);
        st2.pc = kCode;
        return van_run(c2, &st2, 0, nullptr) == VAN_EXIT_SYSCALL ? st2.x[2] : ~0ull;
    };
    // both vCPUs keep banks of g's space, c2 also one of the other space
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 1);
    CHECK_EQ(run2(g.as), 1);
    CHECK_EQ(run2(as2), 100);

    // the data page of g's space remapped; the space's part of the flush
    uint8_t* d = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(d, 0, 4096);
    d[0] = 2;
    g.owned.push_back(d);
    g.pages[kData] = {d, VAN_PROT_READ | VAN_PROT_WRITE};
    van_aspace_flush_tlb_deferred(g.as, kData, 4096);
    // the banks keep their entries until each vCPU drops them
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 1);
    van_cpu_flush_tlb_range(g.c, g.as, kData, 4096);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 2);
    CHECK_EQ(run2(g.as), 1);
    van_cpu_set_aspace(c2, as2);
    // c2 drops the range of g's space from its kept bank, the other space's stays
    van_cpu_flush_tlb_range(c2, g.as, kData, 4096);
    const uint64_t fills = [&] { van_stats s{}; van_cpu_get_stats(c2, &s); return s.tlb_fills; }();
    CHECK_EQ(run2(as2), 100);
    {
        van_stats s{};
        van_cpu_get_stats(c2, &s);
        CHECK_EQ(s.tlb_fills, fills);  // the other space's entry was kept
    }
    CHECK_EQ(run2(g.as), 2);

    // a code page remapped to other code: the deferred flush makes the
    // translation be checked again, so both vCPUs run the new code
    const uint64_t translated = g.stats().blocks_translated;
    std::vector<uint32_t> code2;
    li(code2, 1, kData);
    code2.push_back(ldr_u(3, 2, 1, 0));
    code2.push_back(movz(2, 77));
    code2.push_back(svc(0));
    g.pages.erase(kCode);  // a new host page for the code
    g.load(kCode, code2);
    van_aspace_flush_tlb_deferred(g.as, kCode, 4096);
    van_cpu_flush_tlb_range(g.c, g.as, kCode, 4096);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 77);
    CHECK(g.stats().blocks_translated > translated);
    van_cpu_flush_tlb_range(c2, g.as, kCode, 4096);
    CHECK_EQ(run2(g.as), 77);

    // everything: the data page again, flushed as all of the space
    uint8_t* d3 = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(d3, 0, 4096);
    d3[0] = 3;
    g.owned.push_back(d3);
    g.pages[kData] = {d3, VAN_PROT_READ | VAN_PROT_WRITE};
    van_aspace_flush_tlb_deferred(g.as, 0, UINT64_MAX);
    van_cpu_flush_tlb_range(g.c, g.as, 0, UINT64_MAX);
    van_cpu_flush_tlb_range(c2, g.as, 0, UINT64_MAX);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 77);
    CHECK_EQ(run2(g.as), 77);
    CHECK_EQ(run2(as2), 100);

    van_cpu_set_aspace(c2, nullptr);
    van_cpu_destroy(c2);
    van_aspace_destroy(as2);
}

TEST(flush_tlb_resets_links_into_the_page) {
    // A block on another page links into the flushed one; the link must go
    // through verification too.
    Guest g;
    g.map(kCode + 0x1000, VAN_PROT_READ | VAN_PROT_EXEC);
    g.code(kCode + 0x1000, {movz(0, 1), svc(0)});
    g.load(kCode, {movz(3, 0), b(0x1000 / 4 - 1)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);  // now through the patched link
    CHECK_EQ(g.st.x[0], 1);
    uint8_t* c2 = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(c2, 0, 4096);
    const uint32_t w[2] = {movz(0, 2), svc(0)};
    std::memcpy(c2, w, 8);
    g.owned.push_back(c2);
    g.pages[kCode + 0x1000] = {c2, VAN_PROT_READ | VAN_PROT_EXEC};
    van_aspace_flush_tlb(g.as, kCode + 0x1000, 4096);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 2);
}

TEST(blocks_invalidated_counted_once_by_the_engine) {
    // A block killed in a space that several vCPUs have selected counts on
    // each of them (van_stats) and once for the engine; one killed in a
    // space no vCPU has selected only for the engine; those of a destroyed
    // space not at all.
    std::vector<uint32_t> code;
    for (int i = 0; i < 8; ++i) code.push_back(addi(2, 2, 1));
    code.push_back(svc(0));
    van_engine_config cfg{};
    cfg.max_block_insns = 4;  // three blocks
    Guest g(&cfg);
    g.load(kCode, code);
    const van_mmu_ops ops{&Guest::translate};
    van_cpu* others[2] = {van_cpu_create(g.e), van_cpu_create(g.e)};
    for (van_cpu* c : others) van_cpu_set_aspace(c, g.as);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    const uint64_t blocks = g.stats().blocks_translated;
    CHECK(blocks >= 2);
    auto summed = [&] {
        uint64_t n = g.stats().blocks_invalidated;
        for (van_cpu* c : others) {
            van_stats s;
            van_cpu_get_stats(c, &s);
            n += s.blocks_invalidated;
        }
        return n;
    };
    CHECK_EQ(van_engine_blocks_invalidated(g.e), 0);
    van_aspace_invalidate_all(g.as);
    CHECK_EQ(van_engine_blocks_invalidated(g.e), blocks);
    CHECK_EQ(summed(), 3 * blocks);

    // a second space, its blocks translated by vCPU 0, then left
    van_aspace* other = van_aspace_create(g.e, &ops, &g);
    van_cpu_set_aspace(g.c, other);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    van_cpu_set_aspace(g.c, g.as);
    van_aspace_invalidate_all(other);
    CHECK_EQ(van_engine_blocks_invalidated(g.e), 2 * blocks);
    CHECK_EQ(summed(), 3 * blocks);

    // translated again and destroyed: no invalidation
    van_cpu_set_aspace(g.c, other);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    van_aspace_destroy(other);
    CHECK_EQ(van_engine_blocks_invalidated(g.e), 2 * blocks);
    van_cpu_set_aspace(g.c, g.as);
    for (van_cpu* c : others) van_cpu_destroy(c);
}
