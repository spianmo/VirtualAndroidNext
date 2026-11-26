// SPDX-License-Identifier: GPL-2.0-or-later
//
// Run loop: exits, translation cache, chaining, return ring, indirect table,
// fusions, block limits, budget and pending polling.
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <map>
#include <random>
#include <string>
#include <thread>

#include "check.h"
#include "guest.h"
#include "gadget_names.h"
#include "internal.h"

using namespace a64;
using testenv::Guest;

extern "C" int van_test_c_api(void);

namespace {

constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kData = 0x10000000;

std::string gadget_name(const void* addr) {
    for (uint32_t i = 0; i < van::G_COUNT; ++i)
        if (van::kGadgetAddr[i] == addr) return van::kGadgetName[i];
    return "?";
}

// The first gadget of a pair gadget, or g.
const void* unpaired(const void* g) {
    for (const auto& x : van::kPairs)
        if (x.p != van::G_COUNT && van::kGadgetAddr[x.p] == g) return van::kGadgetAddr[x.a];
    return g;
}

// Gadget names of the block translated at pc (stream entries only; a pair
// gadget shows as its first gadget unless raw, the second keeps its entry).
std::vector<std::string> block_gadgets(Guest& g, uint64_t pc, bool raw = false) {
    van_exit ex{};
    van::Block* b = van::translate_block(g.e, g.as, nullptr, pc, &ex);
    std::vector<std::string> out;
    if (!b) return out;
    for (size_t i = 0; i < b->nwords; i += 2) {
        const void* a = reinterpret_cast<const void*>(b->stream[i]);
        out.push_back(gadget_name(raw ? a : unpaired(a)));
    }
    van::free_block(b);
    return out;
}

bool has_pair(const char* a, const char* b) {
    for (const auto& x : van::kPairs)
        if (x.p != van::G_COUNT && !std::strcmp(van::kGadgetName[x.a], a) && !std::strcmp(van::kGadgetName[x.b], b))
            return true;
    return false;
}

}  // namespace

TEST(exit_svc_resumes_after) {
    Guest g;
    g.load(kCode, {movz(0, 7), svc(0x42), addi(0, 0, 1), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.ex.pc, kCode + 8);
    CHECK_EQ(g.st.pc, kCode + 8);
    CHECK_EQ(g.ex.imm, 0x42);
    CHECK_EQ(g.ex.insn, svc(0x42));
    CHECK_EQ(g.ex.esr >> 26, 0x15);
    CHECK_EQ(g.ex.esr & 0xffff, 0x42);
    CHECK_EQ(g.st.x[0], 7);
    CHECK_EQ(g.resume(), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 8);
    CHECK_EQ(g.st.pc, kCode + 16);
}

TEST(exit_brk_hlt_udf_undefined) {
    Guest g;
    g.load(kCode, {nop(), brk(0x3e8)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_BREAKPOINT);
    CHECK_EQ(g.ex.pc, kCode + 4);
    CHECK_EQ(g.ex.imm, 0x3e8);
    CHECK_EQ(g.ex.esr >> 26, 0x3c);
    g.load(kCode + 0x100, {hlt(5)});
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_UNDEFINED);
    CHECK_EQ(g.ex.imm, 5);
    CHECK_EQ(g.ex.flags, 0);
    CHECK_EQ(g.ex.esr >> 26, 0);
    g.load(kCode + 0x200, {udf(0x1234)});
    CHECK_EQ(g.run(kCode + 0x200), VAN_EXIT_UNDEFINED);
    CHECK_EQ(g.ex.imm, 0x1234);
    g.load(kCode + 0x300, {movz(1, 1), 0x04a00000u});  // SVE: outside the profile
    CHECK_EQ(g.run(kCode + 0x300), VAN_EXIT_UNDEFINED);
    CHECK_EQ(g.ex.pc, kCode + 0x304);
    CHECK_EQ(g.ex.flags, 0);
    CHECK_EQ(g.st.x[1], 1);
    g.load(kCode + 0x400, {0xdac10020u});  // PACIA (non-hint PAuth): undefined
    CHECK_EQ(g.run(kCode + 0x400), VAN_EXIT_UNDEFINED);
    CHECK_EQ(g.ex.flags, 0);
}

TEST(e2_forms_execute) {
    // FP/SIMD, exclusives and LSE atomics run (E1 exited Undefined with
    // VAN_EXIT_F_UNIMPLEMENTED for them): fadd d0,d1,d2; ldr q0,[x1];
    // ldxr x0,[x1]; ldadd x0,x1,[x2]; cas w0,w1,[x2]; stxr w2,x0,[x1];
    // stxp w3,x0,x1,[x2]; ldxp x0,x1,[x2]; casp x0,x1,x2,x3,[x4]; swp x0,x1,[x2]
    const uint32_t words[] = {0x1e622820u, 0x3dc00020u, 0xc85f7c20u, 0xf8200041u, 0x88a07c41u,
                              0xc8027c20u, 0xc8230440u, 0xc87f0440u, 0x48207c82u, 0xf8208041u};
    Guest g;
    g.map(kData);
    for (size_t i = 0; i < sizeof(words) / 4; ++i) {
        for (int r = 1; r <= 4; ++r) g.st.x[r] = kData + 0x100;
        g.load(kCode + 0x100 * i, {words[i], svc(0)});
        CHECK_EQ(g.run(kCode + 0x100 * i), VAN_EXIT_SYSCALL);
        CHECK_EQ(g.ex.flags, 0);
    }
}

TEST(guest_register_18_and_register_31) {
    Guest g;
    g.map(kData);
    g.st.sp = kData + 0x800;
    g.load(kCode, {movz(18, 5), addi(19, 18, 1), addi(20, SP, 8), orrr(21, ZR, 19),
                   addi(SP, SP, 16), addsi(ZR, 19, 1), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[18], 5);
    CHECK_EQ(g.st.x[19], 6);
    CHECK_EQ(g.st.x[20], kData + 0x808);
    CHECK_EQ(g.st.x[21], 6);
    CHECK_EQ(g.st.sp, kData + 0x810);
}

TEST(nzcv_in_pstate) {
    Guest g;
    g.st.pstate = 0x90000000;  // N and V
    g.load(kCode, {mrs(0, NZCV), cmpi(ZR, 0), mrs(1, NZCV), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 0x90000000);
    CHECK_EQ(g.st.x[1], 0x60000000);  // Z and C
    CHECK_EQ(g.st.pstate, 0x60000000);
}

TEST(translation_cache_reuses_blocks) {
    Guest g;
    g.load(kCode, {addi(0, 0, 1), svc(0)});
    for (int i = 0; i < 5; ++i) g.run(kCode);
    CHECK_EQ(g.st.x[0], 5);
    CHECK_EQ(g.stats().blocks_translated, 1);
    // Another address space: separate cache, same VA, different code.
    Guest h;
    h.load(kCode, {addi(0, 0, 2), svc(0)});
    h.run(kCode);
    CHECK_EQ(h.st.x[0], 2);
}

// A run whose PC has been entered before (as after a system call) enters its
// first block through the indirect table without the engine mutex; a killed
// block is never entered that way.
TEST(run_entry_through_the_table) {
    Guest g;
    g.load(kCode, {addi(0, 0, 1), svc(0)});
    // with the engine mutex held by another thread: the run must not need it
    auto run_while_locked = [&g] {
        g.e->mu.lock();
        auto done = std::async(std::launch::async, [&g] { return g.run(kCode); });
        const bool in_time = done.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
        g.e->mu.unlock();
        const uint32_t kind = done.get();
        return in_time && kind == VAN_EXIT_SYSCALL;
    };
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);  // translated
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);  // cached: entered in the table
    CHECK(run_while_locked());
    CHECK(run_while_locked());
    CHECK_EQ(g.st.x[0], 4);
    CHECK_EQ(g.stats().blocks_translated, 1);
    // A new version of the code: the old block dies with its table entry.
    g.load(kCode, {addi(0, 0, 10), svc(0)});
    van_aspace_invalidate(g.as, kCode, VAN_GUEST_PAGE_SIZE);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 14);
    CHECK_EQ(g.stats().blocks_translated, 2);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK(run_while_locked());
    CHECK_EQ(g.st.x[0], 34);
    CHECK_EQ(g.stats().blocks_translated, 2);
    // Pending bits at the entry: reported before anything runs.
    van_cpu_post(g.c, VAN_PENDING_KICK);
    CHECK_EQ(g.run(kCode), VAN_EXIT_IRQ);
    CHECK_EQ(g.st.x[0], 34);
    van_cpu_clear(g.c, VAN_PENDING_KICK);
}

// The dispatcher finds a published block without the engine mutex: with
// the mutex held by another thread, a run whose first block is cached (not
// in the table) and that takes an unresolved link to a cached block
// completes; the link is patched and the first block entered in the table
// once the mutex is free.
TEST(cached_blocks_found_without_the_mutex) {
    Guest g;
    // A: cbz x2 -> C, else x0 += 1; C (16 instructions on): x0 += 100
    std::vector<uint32_t> code = {cbz(2, 16), addi(0, 0, 1), svc(0)};
    code.resize(16, 0);
    code.push_back(addi(0, 0, 100));
    code.push_back(svc(0));
    g.load(kCode, code);
    const uint64_t kC = kCode + 4 * 16;
    auto run_while_locked = [&g](uint64_t pc) {
        g.e->mu.lock();
        auto done = std::async(std::launch::async, [&g, pc] { return g.run(pc); });
        const bool in_time = done.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
        g.e->mu.unlock();
        const uint32_t kind = done.get();
        return in_time && kind == VAN_EXIT_SYSCALL;
    };
    g.st.x[2] = 1;
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);  // A translated; its link to C unresolved
    CHECK_EQ(g.run(kC), VAN_EXIT_SYSCALL);     // C translated
    CHECK_EQ(g.st.x[0], 101);
    const van_stats s0 = g.stats();
    CHECK_EQ(s0.blocks_translated, 2);
    g.st.x[2] = 0;
    CHECK(run_while_locked(kCode));  // A found, its link to C resolved to the cached C
    CHECK_EQ(g.st.x[0], 201);
    const van_stats s1 = g.stats();
    CHECK_EQ(s1.blocks_translated, 2);
    CHECK_EQ(s1.blocks_found_unlocked, s0.blocks_found_unlocked + 2);
    CHECK_EQ(s1.resolve_exits, s0.resolve_exits + 1);
    CHECK_EQ(s1.links_patched, s0.links_patched);  // the mutex was held: not patched
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);      // the mutex is free: patched, A in the table
    CHECK_EQ(g.st.x[0], 301);
    const van_stats s2 = g.stats();
    CHECK_EQ(s2.links_patched, s1.links_patched + 1);
    CHECK_EQ(s2.resolve_exits, s1.resolve_exits + 1);
    CHECK(run_while_locked(kCode));  // from the table through the patched link
    CHECK_EQ(g.st.x[0], 401);
    const van_stats s3 = g.stats();
    CHECK_EQ(s3.resolve_exits, s2.resolve_exits);
    CHECK_EQ(s3.blocks_found_unlocked, s2.blocks_found_unlocked);
    CHECK_EQ(s3.blocks_translated, 2);
    // A new version of the code: the killed blocks are not found again
    const uint32_t add50 = addi(0, 0, 50);
    std::memcpy(g.host(kC), &add50, 4);
    van_aspace_invalidate(g.as, kCode, VAN_GUEST_PAGE_SIZE);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 451);
    CHECK_EQ(g.stats().blocks_translated, 4);
}

TEST(two_aspaces_one_engine) {
    Guest g;
    std::map<uint64_t, Guest::Page> other;
    struct Ctx {
        std::map<uint64_t, Guest::Page>* pages;
    } ctx{&other};
    auto tr = [](void* c, uint64_t va, uint32_t, van_page* out) -> int {
        auto* p = static_cast<Ctx*>(c)->pages;
        auto it = p->find(va);
        if (it == p->end()) return -1;
        out->host = it->second.host;
        out->prot = it->second.prot;
        return 0;
    };
    const van_mmu_ops ops{tr};
    van_aspace* as2 = van_aspace_create(g.e, &ops, &ctx);
    static uint8_t page2[VAN_GUEST_PAGE_SIZE] __attribute__((aligned(4096)));
    const uint32_t code2[] = {addi(0, 0, 100), svc(0)};
    std::memcpy(page2, code2, sizeof code2);
    other[kCode] = {page2, VAN_PROT_READ | VAN_PROT_EXEC};
    g.load(kCode, {addi(0, 0, 1), svc(0)});
    g.run(kCode);
    CHECK_EQ(g.st.x[0], 1);
    van_cpu_set_aspace(g.c, as2);
    g.run(kCode);
    CHECK_EQ(g.st.x[0], 101);
    van_cpu_set_aspace(g.c, g.as);
    g.run(kCode);
    CHECK_EQ(g.st.x[0], 102);
    van_cpu_set_aspace(g.c, nullptr);
    van_aspace_destroy(as2);
    van_cpu_set_aspace(g.c, g.as);
}

TEST(chaining_loop_stays_in_stream) {
    Guest g;
    // x0 = 100000 iterations of a two-block loop.
    std::vector<uint32_t> c;
    li(c, 0, 100000);
    c.push_back(addi(1, 1, 1));   // L:
    c.push_back(b(1));            // block end, direct link
    c.push_back(subsi(0, 0, 1));
    c.push_back(bcond(NE, -3));
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[1], 100000);
    const van_stats s = g.stats();
    CHECK(s.dispatches < 10);
    CHECK(s.links_patched + s.links_prepatched >= 2);
    CHECK(s.blocks_translated <= 4);
    // The block at L is translated first: the loop's back edge to it is
    // patched when the second block is published, without an exit.
    CHECK(s.links_prepatched >= 1);
    CHECK_EQ(s.resolve_exits, s.links_patched);
}

TEST(return_ring_and_indirect_table) {
    Guest g;
    // main: 1000 x { bl f } ; f: add x1, x1, #1 ; ret
    std::vector<uint32_t> c;
    li(c, 0, 1000);
    const size_t loop = c.size();
    c.push_back(bl(5));               // -> f
    c.push_back(subsi(0, 0, 1));
    c.push_back(bcond(NE, -2));
    c.push_back(svc(0));
    c.push_back(nop());
    c.push_back(nop());
    c.push_back(addi(1, 1, 1));       // f (loop + 5)
    c.push_back(ret());
    (void)loop;
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[1], 1000);
    van_stats s = g.stats();
    CHECK(s.indirect_misses <= 1);
    CHECK(s.dispatches < 10);

    // BR through a register to four alternating targets: the table serves
    // them after the first miss of each.
    Guest h;
    std::vector<uint32_t> d;
    li(d, 0, 4000);
    const size_t top = d.size();
    d.push_back(0x92400402u);          // and x2, x0, #3
    d.push_back(adr(3, 4 * 6));        // x3 = table base (top + 7)
    d.push_back(0x8b020c63u);          // add x3, x3, x2, lsl #3
    d.push_back(br(3));
    d.push_back(nop());
    d.push_back(nop());
    d.push_back(nop());
    for (int k = 0; k < 4; ++k) {      // targets: add x4, x4, #(k+1); b back
        d.push_back(addi(4, 4, uint32_t(k + 1)));
        d.push_back(b(int32_t(top + 7 + 8) - int32_t(d.size())));
    }
    d.push_back(subsi(0, 0, 1));       // top + 15
    d.push_back(bcond(NE, int32_t(top) - int32_t(d.size())));
    d.push_back(svc(0));
    h.load(kCode, d);
    CHECK_EQ(h.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(h.st.x[4], 1000 * (1 + 2 + 3 + 4));
    s = h.stats();
    CHECK_EQ(s.indirect_misses, 4);
}

TEST(indirect_table_targets_64k_apart) {
    // BR to four alternating targets 64 KiB apart (they differ only in bits
    // 16 and 17): each has its own table slot, so only the first branch to
    // each misses.
    constexpr uint64_t kTargets = kCode + 0x100000;
    Guest h;
    std::vector<uint32_t> d;
    li(d, 0, 4000);
    li(d, 5, kTargets);
    const size_t top = d.size();
    d.push_back(0x92400402u);              // and x2, x0, #3
    d.push_back(addr(3, 5, 2) | (16u << 10));  // add x3, x5, x2, lsl #16
    d.push_back(br(3));
    const size_t back = d.size();
    d.push_back(subsi(0, 0, 1));
    d.push_back(bcond(NE, int32_t(top) - int32_t(d.size())));
    d.push_back(svc(0));
    h.load(kCode, d);
    for (uint32_t k = 0; k < 4; ++k) {     // add x4, x4, #(k+1); b back
        const uint64_t t = kTargets + uint64_t(k) * 0x10000;
        const int64_t off = (int64_t(kCode + 4 * back) - int64_t(t + 4)) / 4;
        h.load(t, {addi(4, 4, k + 1), b(int32_t(off))});
    }
    CHECK_EQ(h.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(h.st.x[4], 1000 * (1 + 2 + 3 + 4));
    CHECK_EQ(h.stats().indirect_misses, 4);
}

TEST(pc_alignment_and_tagged_branch) {
    Guest g;
    g.load(kCode, {br(0)});
    g.st.x[0] = kCode + 0x102;
    CHECK_EQ(g.run(kCode), VAN_EXIT_PC_ALIGNMENT);
    CHECK_EQ(g.ex.pc, kCode + 0x102);
    CHECK_EQ(g.ex.fault_addr, kCode + 0x102);
    CHECK_EQ(g.ex.esr >> 26, 0x22);
    // A tagged target branches to the untagged address (bit 55 clear).
    g.load(kCode + 0x100, {movz(5, 9), svc(0)});
    g.st.x[0] = (0x5aull << 56) | (kCode + 0x100);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[5], 9);
    CHECK_EQ(g.st.pc, kCode + 0x108);
}

// A load or store with SP as its base checks SP's alignment first
// (SCTLR_EL1.SA0); prefetches and other bases do not.
TEST(sp_alignment_exit) {
    Guest g;
    g.map(kData);
    g.wr64(kData + 0x800, 0x1122334455667788ull);
    const uint32_t prfm_sp = 0xF9800000u | (SP << 5);  // prfm pldl1keep, [sp]
    g.load(kCode, {prfm_sp, ldr_u(3, 1, SP, 0), svc(0)});
    g.st.sp = kData + 0x808;
    g.st.x[1] = 7;
    CHECK_EQ(g.run(kCode), VAN_EXIT_SP_ALIGNMENT);
    CHECK_EQ(g.ex.pc, kCode + 4);
    CHECK_EQ(g.st.pc, kCode + 4);
    CHECK_EQ(g.ex.fault_addr, kData + 0x808);
    CHECK_EQ(g.ex.esr, (0x26ull << 26) | (1ull << 25));
    CHECK_EQ(g.st.x[1], 7);
    g.st.sp = kData + 0x800;
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[1], 0x1122334455667788ull);
    // A misaligned general base is fine; a pre-index store through SP
    // faults before its writeback; so do an exclusive and an atomic.
    g.load(kCode + 0x100, {ldr_u(3, 2, 3, 0), stp_x(1, 2, SP, -16) | (3u << 23), svc(0)});
    g.st.x[3] = kData + 0x801;
    g.st.sp = kData + 0x804;
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_SP_ALIGNMENT);
    CHECK_EQ(g.ex.pc, kCode + 0x104);
    CHECK_EQ(g.st.sp, kData + 0x804);
    g.load(kCode + 0x200, {ldxr(3, 4, SP), svc(0)});
    CHECK_EQ(g.run(kCode + 0x200), VAN_EXIT_SP_ALIGNMENT);
    g.load(kCode + 0x300, {lse(0, 3, 1, 4, SP), svc(0)});
    CHECK_EQ(g.run(kCode + 0x300), VAN_EXIT_SP_ALIGNMENT);
    g.st.sp = kData + 0x810;
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.sp, kData + 0x800);
    // Single-stepped blocks check it too.
    g.st.sp = kData + 0x808;
    g.st.pc = kCode + 4;
    CHECK_EQ(van_run_step(g.c, &g.st, &g.ex), VAN_EXIT_SP_ALIGNMENT);
    // Once per block while SP moves by multiples of 16; again after any
    // other write to SP.
    g.load(kCode + 0x400, {ldr_u(3, 1, SP, 0), ldr_u(3, 2, SP, 8), stp_x(1, 2, SP, -16) | (3u << 23),
                           subi(SP, SP, 32), ldr_u(3, 3, SP, 0), addi(SP, SP, 8), ldr_u(3, 4, SP, 0),
                           svc(0)});
    int checks = 0, sp = 0;
    for (const std::string& n : block_gadgets(g, kCode + 0x400)) {
        const bool folded = n.size() > 5 && n.compare(n.size() - 5, 5, "_sp_c") == 0;
        checks += n == "sp_check" || folded;
        sp += folded || (n.size() > 3 && n.compare(n.size() - 3, 3, "_sp") == 0);
    }
    CHECK_EQ(checks, 2);
    CHECK_EQ(sp, 5);  // every access through SP has its SP gadget
    g.st.sp = kData + 0x800;
    CHECK_EQ(g.run(kCode + 0x400), VAN_EXIT_SP_ALIGNMENT);
    CHECK_EQ(g.ex.pc, kCode + 0x418);
    CHECK_EQ(g.st.sp, kData + 0x800 - 16 - 32 + 8);
    g.load(kCode + 0x500, {ldr_u(3, 1, SP, 0), addi(SP, 5, 0), ldr_u(3, 2, SP, 0), svc(0)});
    g.st.x[5] = kData + 0x804;
    g.st.sp = kData + 0x800;
    CHECK_EQ(g.run(kCode + 0x500), VAN_EXIT_SP_ALIGNMENT);
    CHECK_EQ(g.ex.pc, kCode + 0x508);
    CHECK_EQ(g.ex.fault_addr, kData + 0x804);
}

TEST(instruction_fetch_faults) {
    Guest g;
    CHECK_EQ(g.run(0x123000), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.access, VAN_ACCESS_EXEC);
    CHECK_EQ(g.ex.fault, VAN_FAULT_TRANSLATION);
    CHECK_EQ(g.ex.fault_addr, 0x123000);
    CHECK_EQ(g.ex.esr >> 26, 0x20);
    g.map(kData, VAN_PROT_READ | VAN_PROT_WRITE);  // not executable
    CHECK_EQ(g.run(kData), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.fault, VAN_FAULT_PERMISSION);
    // Falling off the end of a page into an unmapped one.
    g.load(kCode + 0xff8, {movz(1, 1), movz(2, 2)});
    CHECK_EQ(g.run(kCode + 0xff8), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.pc, kCode + 0x1000);
    CHECK_EQ(g.st.x[2], 2);
    // A branch to an unmapped target reports the target.
    g.load(kCode + 0x10, {b(0x10000)});
    CHECK_EQ(g.run(kCode + 0x10), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.pc, kCode + 0x10 + 0x40000);
}

TEST(blocks_end_at_page_and_limit) {
    van_engine_config cfg{};
    cfg.max_block_insns = 4;
    Guest g(&cfg);
    std::vector<uint32_t> c;
    for (int i = 0; i < 10; ++i) c.push_back(addi(0, 0, 1));
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 10);
    CHECK_EQ(g.stats().blocks_translated, 3);
    CHECK_EQ(g.stats().insns_translated, 11);
    // Straight-line code across a page boundary: two blocks.
    Guest h;
    h.map(kCode, VAN_PROT_READ | VAN_PROT_EXEC);
    h.map(kCode + 0x1000, VAN_PROT_READ | VAN_PROT_EXEC);
    h.code(kCode + 0xff8, {addi(0, 0, 1), addi(0, 0, 1), addi(0, 0, 1), svc(0)});
    CHECK_EQ(h.run(kCode + 0xff8), VAN_EXIT_SYSCALL);
    CHECK_EQ(h.st.x[0], 3);
    CHECK_EQ(h.stats().blocks_translated, 2);
}

TEST(fusion_compare_branch) {
    Guest g;
    g.load(kCode, {cmpi(0, 5), bcond(EQ, 3), movz(1, 1), svc(0), movz(1, 2), svc(0)});
    const auto names = block_gadgets(g, kCode);
    CHECK(!names.empty() && names[0] == "fcb_cmp_imm_x_eq");
    g.st.x[0] = 5;
    g.run(kCode);
    CHECK_EQ(g.st.x[1], 2);
    CHECK_EQ(g.st.pstate, 0x60000000);
    g.st.x[0] = 4;
    g.run(kCode);
    CHECK_EQ(g.st.x[1], 1);
    CHECK_EQ(g.st.pstate, 0x80000000);
    // tst x1, #0xff00 ; b.ne
    g.load(kCode + 0x100, {0xf278103fu, bcond(NE, 2), svc(1), svc(2)});
    CHECK(block_gadgets(g, kCode + 0x100)[0] == "fcb_tst_imm_x_ne");
    g.st.x[1] = 0x100;
    g.run(kCode + 0x100);
    CHECK_EQ(g.ex.imm, 2);
    g.st.x[1] = 0x10000;
    g.run(kCode + 0x100);
    CHECK_EQ(g.ex.imm, 1);
}

TEST(fusion_adrp_add_ldr) {
    Guest g;
    g.load(kCode, {adrp(0, 3), addi(1, 0, 0x10), svc(0)});
    const auto n1 = block_gadgets(g, kCode);
    CHECK(n1.size() >= 1 && n1[0] == "movc2");
    g.run(kCode);
    CHECK_EQ(g.st.x[0], kCode + 0x3000);
    CHECK_EQ(g.st.x[1], kCode + 0x3010);
    // ADRP + LDR: fused hit, then a miss that falls back to the plain entries.
    uint8_t* d = g.map(kCode + 0x5000);
    const uint64_t v = 0x1122334455667788ull;
    std::memcpy(d + 0x18, &v, 8);
    g.load(kCode + 0x100, {adrp(2, 5), ldr_u(3, 3, 2, 0x18), svc(0)});
    CHECK(block_gadgets(g, kCode + 0x100)[0] == "adrp_ldr_x");
    g.run(kCode + 0x100);
    CHECK_EQ(g.st.x[2], kCode + 0x5000);
    CHECK_EQ(g.st.x[3], v);
    g.load(kCode + 0x200, {adrp(4, 9), ldr_u(2, 4, 4, 0x20), svc(0)});  // unmapped target
    CHECK_EQ(g.run(kCode + 0x200), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.pc, kCode + 0x204);
    CHECK_EQ(g.ex.fault_addr, kCode + 0x9020);
    CHECK_EQ(g.st.x[4], kCode + 0x9000);
}

TEST(hints_and_prefetches_have_no_gadget) {
    // NOP, BTI c, PACIASP, PRFM (immediate, register, literal) and PRFUM
    // leave nothing in the stream; a fault after them reports its own PC
    // and a single step over one returns the next PC.
    Guest g;
    const uint32_t bti_c = hint(34), paciasp = hint(25);
    const uint32_t prfm_imm = 0xf9800020u, prfm_reg = 0xf8a26820u, prfm_lit = 0xd8000040u, prfum = 0xf8800020u;
    g.load(kCode, {nop(), bti_c, movz(1, 7), paciasp, prfm_imm, prfm_reg, prfm_lit, prfum, addi(1, 1, 1),
                   nop(), svc(0)});
    std::vector<std::string> names;
    for (const std::string& n : block_gadgets(g, kCode))
        if (n != "?") names.push_back(n);  // not a data word
    CHECK_EQ(names.size(), size_t(3));  // movc, add_imm_x, exit_insn
    for (const std::string& n : names) CHECK(n != "nop");
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[1], 8);
    CHECK_EQ(g.ex.pc, kCode + 4 * 11);
    g.load(kCode + 0x100, {nop(), paciasp, ldr_u(3, 2, 0, 0), svc(0)});
    g.st.x[0] = kData + 0x3000;  // unmapped
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.pc, kCode + 0x108);
    g.st.pc = kCode + 0x100;
    CHECK_EQ(van_run_step(g.c, &g.st, &g.ex), VAN_EXIT_BUDGET);
    CHECK_EQ(g.st.pc, kCode + 0x104);
}

TEST(result_forwarding) {
    // An instruction whose first source is the register the one before it
    // wrote takes it from x19 (its _f gadget); results are the
    // architecture's, also when the producer's load misses the TLB (the
    // slow path), and a block entered at the consumer reads the register file.
    Guest g;
    g.map(kData);
    g.wr64(kData, kData + 0x100);
    g.wr64(kData + 0x100, 41);
    std::vector<uint32_t> c;
    li(c, 1, kData);
    c.push_back(ldr_u(3, 2, 1, 0));    // x2 = [x1]        producer
    c.push_back(ldr_u(3, 3, 2, 0));    // x3 = [x2]        _f (base x2), producer
    c.push_back(addi(4, 3, 1));        // x4 = x3 + 1      _f
    c.push_back(addi(5, 4, 1, false)); // w5 = w4 + 1      _f
    c.push_back(cbz(5, 3));            //                  _f
    c.push_back(movz(6, 7));
    c.push_back(svc(0));
    c.push_back(movz(6, 9));
    c.push_back(svc(0));
    g.load(kCode, c);
    const size_t first = c.size() - 9;  // the ldr x2
    const auto names = block_gadgets(g, kCode + 4 * first);
    CHECK(names.size() >= 5);
    CHECK(names[0] == "ldrx_off");
    CHECK(names[1] == "ldrx_off_f");
    CHECK(names[2] == "add_imm_x_f");
    CHECK(names[3] == "add_imm_w_f");
    CHECK(names[4] == "cbz_x_f");
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);  // first run: every load misses the TLB
    CHECK_EQ(g.st.x[3], 41);
    CHECK_EQ(g.st.x[5], 43);
    CHECK_EQ(g.st.x[6], 7);
    g.wr64(kData + 0x100, 0xffffffffull);  // w5 wraps to 1, still not zero
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[4], 0x100000000ull);
    CHECK_EQ(g.st.x[5], 1);
    g.wr64(kData + 0x100, 0xfffffffeull);  // w5 = 0: taken
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[6], 9);
    // entered at the add: its own block reads x3 from the register file
    g.st.x[3] = 100;
    g.st.pc = kCode + 4 * (first + 2);
    CHECK_EQ(g.resume(), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[5], 102);
    CHECK(block_gadgets(g, kCode + 4 * (first + 2))[0] == "add_imm_x");
}

TEST(budget_bounds_execution) {
    Guest g;
    g.load(kCode, {addi(0, 0, 1), b(-1)});  // infinite loop
    CHECK_EQ(g.run(kCode, 1000), VAN_EXIT_BUDGET);
    CHECK(g.st.x[0] > 0 && g.st.x[0] <= 1000);
    const uint64_t first = g.st.x[0];
    CHECK_EQ(g.resume(1000), VAN_EXIT_BUDGET);
    CHECK(g.st.x[0] > first && g.st.x[0] <= first + 1000);
    // A budget below the first block's size still runs that block once.
    CHECK_EQ(g.resume(1), VAN_EXIT_BUDGET);
}

TEST(pending_polled_at_transitions) {
    Guest g;
    g.load(kCode, {addi(0, 0, 1), b(-1)});
    van_cpu_post(g.c, VAN_PENDING_IRQ);
    CHECK_EQ(g.run(kCode), VAN_EXIT_IRQ);
    CHECK_EQ(g.ex.pending, VAN_PENDING_IRQ);
    CHECK_EQ(g.st.x[0], 0);
    CHECK_EQ(g.st.pc, kCode);
    van_cpu_clear(g.c, VAN_PENDING_IRQ);
    van_cpu_post(g.c, VAN_PENDING_STOP | VAN_PENDING_IRQ);
    CHECK_EQ(g.run(kCode), VAN_EXIT_STOP);
    van_cpu_clear(g.c, ~0u);
    // Posted from another thread while the guest spins.
    std::atomic<bool> go{false};
    std::thread t([&] {
        while (!go.load()) std::this_thread::yield();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        van_cpu_post(g.c, VAN_PENDING_KICK);
    });
    go = true;
    const auto t0 = std::chrono::steady_clock::now();
    CHECK_EQ(g.run(kCode, 0), VAN_EXIT_IRQ);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
    t.join();
    CHECK(g.st.x[0] > 1000);
    CHECK(ms < 5000);
    CHECK_EQ(g.ex.pending, VAN_PENDING_KICK);
    CHECK((g.st.pc == kCode) || (g.st.pc == kCode + 4));
}

TEST(table_undefined_and_unimplemented_exits) {
    // Every undefined row exits Undefined (no flag) and every unimplemented
    // row exits Undefined with VAN_EXIT_F_UNIMPLEMENTED, for random fills.
    Guest g;
    g.map(kCode, VAN_PROT_READ | VAN_PROT_EXEC);
    uint64_t s = 0x9e3779b97f4a7c15ull;
    auto rnd = [&] {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return uint32_t(s >> 17);
    };
    uint64_t pc = kCode;
    for (const van::FormDesc& f : van::kForms) {
        if (f.status == van::FormStatus::Impl) continue;
        int tried = 0;
        for (int i = 0; i < 2000 && tried < 8; ++i) {
            const uint32_t w = f.value | (rnd() & ~f.mask);
            if (van::decode(w) != &f) continue;
            ++tried;
            g.code(pc, {w});
            van_aspace_invalidate(g.as, pc, 4);
            CHECK_EQ(g.run(pc), VAN_EXIT_UNDEFINED);
            CHECK_EQ(g.ex.pc, pc);
            CHECK_EQ(g.ex.insn, w);
            CHECK_EQ(g.ex.flags, f.status == van::FormStatus::Unimpl ? VAN_EXIT_F_UNIMPLEMENTED : 0u);
            pc = kCode + ((pc + 4 - kCode) & 0xffc);
        }
        if (tried == 0) std::fprintf(stderr, "form %s: no encoding reached\n", f.name);
        CHECK(tried > 0);
    }
}

TEST(c_api_from_c) { CHECK(van_test_c_api()); }

TEST(single_step_runs_one_instruction) {
    Guest g;
    g.map(kData);
    // 0: movz x0,#1   1: cmp x0,#1   2: b.eq +2   3: movz x0,#9   4: bl +3
    // 5: ldr x2,[x1]  6: svc         7: add x0,x0,#1   8: ret
    std::vector<uint32_t> c = {movz(0, 1), cmpi(0, 1), bcond(0, 2), movz(0, 9),
                               bl(3), ldr_u(3, 2, 1, 0), svc(5), addi(0, 0, 1), ret()};
    g.load(kCode, c);
    g.st.x[1] = 0x20000000;  // unmapped
    g.st.pc = kCode;
    const uint64_t path[] = {1, 2, 4, 7, 8, 5};  // pc index after each step
    for (uint64_t next : path) {
        CHECK_EQ(van_run_step(g.c, &g.st, &g.ex), VAN_EXIT_BUDGET);
        CHECK_EQ(g.st.pc, kCode + 4 * next);
        CHECK_EQ(g.ex.pc, g.st.pc);
    }
    CHECK_EQ(g.st.x[0], 2);
    CHECK_EQ(g.st.x[30], kCode + 4 * 5);
    // A faulting instruction has no effect and leaves pc on it.
    CHECK_EQ(van_run_step(g.c, &g.st, &g.ex), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.st.pc, kCode + 4 * 5);
    g.st.x[1] = kData;
    g.wr64(kData, 77);
    CHECK_EQ(van_run_step(g.c, &g.st, &g.ex), VAN_EXIT_BUDGET);
    CHECK_EQ(g.st.x[2], 77);
    CHECK_EQ(van_run_step(g.c, &g.st, &g.ex), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.ex.imm, 5);
    CHECK_EQ(g.st.pc, kCode + 4 * 7);
    // Pending bits are reported before the instruction runs.
    g.st.pc = kCode;
    g.st.x[0] = 0;
    van_cpu_post(g.c, VAN_PENDING_IRQ);
    CHECK_EQ(van_run_step(g.c, &g.st, &g.ex), VAN_EXIT_IRQ);
    CHECK_EQ(g.st.pc, kCode);
    CHECK_EQ(g.st.x[0], 0);
    van_cpu_clear(g.c, VAN_PENDING_IRQ);
    // A normal run afterwards uses full blocks and its own fusions.
    const uint64_t before = g.stats().insns_translated;
    g.st.x[1] = kData;
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 2);
    CHECK(g.stats().insns_translated - before >= 6);
}

TEST(translation_cache_budget) {
    // A budget below one block's size empties the cache on every
    // translation; execution is unaffected.
    van_engine_config cfg{};
    cfg.cache_bytes = 1;
    cfg.max_block_insns = 2;
    Guest g(&cfg);
    std::vector<uint32_t> c;
    for (int i = 0; i < 40; ++i) c.push_back(addi(0, 0, 1));
    c.push_back(subsi(1, 1, 1));
    c.push_back(bcond(1, -41));
    c.push_back(svc(0));
    g.load(kCode, c);
    g.st.x[1] = 5;
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 200);
    CHECK(g.stats().blocks_invalidated > 50);
}

TEST(translation_cache_evicts_least_recent_space) {
    // Over the budget, the translations of the address space used least
    // recently go first: three spaces run the same 16-block chain (copied
    // or translated); with room for 2.5 of them, the third drops only the
    // first.
    Guest g;
    const van_mmu_ops ops{&Guest::translate};
    van_aspace* as[3] = {g.as, van_aspace_create(g.e, &ops, &g), van_aspace_create(g.e, &ops, &g)};
    std::vector<uint32_t> c;
    for (int i = 0; i < 16; ++i) {
        c.push_back(addi(0, 0, 1));
        c.push_back(b(1));
    }
    c.push_back(svc(0));
    g.load(kCode, c);
    auto run_in = [&](int i) {
        van_cpu_set_aspace(g.c, as[i]);
        g.st.x[0] = 0;
        CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(g.st.x[0], 16);
        return g.stats().blocks_translated + g.stats().blocks_cloned;
    };
    const uint64_t t0 = run_in(0);
    g.e->cfg.cache_bytes = g.e->live_bytes * 5 / 2;
    const uint64_t t1 = run_in(1);
    CHECK_EQ(t1 - t0, 17);
    CHECK_EQ(g.stats().cache_evictions, 0);
    const uint64_t t2 = run_in(2);
    CHECK_EQ(t2 - t1, 17);
    CHECK_EQ(g.stats().cache_evictions, 1);
    CHECK_EQ(run_in(1), t2);       // kept
    CHECK_EQ(run_in(0), t2 + 17);  // dropped
    van_cpu_set_aspace(g.c, g.as);
    van_aspace_destroy(as[1]);
    van_aspace_destroy(as[2]);
}

TEST(eviction_of_an_unselected_space) {
    // A space no vCPU has selected is evicted in one retire generation (its
    // blocks are not killed one by one) and leaves no block in the indexes
    // of the host pages: a later invalidation of the code, the space
    // selected again and the others run as before.
    Guest g;
    const van_mmu_ops ops{&Guest::translate};
    van_aspace* as[3] = {g.as, van_aspace_create(g.e, &ops, &g), van_aspace_create(g.e, &ops, &g)};
    std::vector<uint32_t> c;
    for (int i = 0; i < 16; ++i) {
        c.push_back(addi(0, 0, 1));
        c.push_back(b(1));
    }
    c.push_back(svc(0));
    g.load(kCode, c);
    auto run_in = [&](int i) {
        van_cpu_set_aspace(g.c, as[i]);
        g.st.x[0] = 0;
        CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(g.st.x[0], 16);
        return g.stats().blocks_translated + g.stats().blocks_cloned;
    };
    auto indexed = [&g] {  // blocks in the indexes of the host pages
        size_t n = 0;
        for (const auto& [page, v] : g.e->frames) n += v.size();
        return n;
    };
    run_in(0);
    g.e->cfg.cache_bytes = g.e->live_bytes * 5 / 2;
    const uint64_t t1 = run_in(1);
    const uint64_t gen = g.e->gen.load();
    const uint64_t inval = van_engine_blocks_invalidated(g.e);
    const uint64_t t2 = run_in(2);  // evicts space 0
    CHECK_EQ(t2 - t1, 17);
    CHECK_EQ(g.stats().cache_evictions, 1);
    CHECK(g.e->gen.load() - gen <= 2);
    CHECK_EQ(van_engine_blocks_invalidated(g.e) - inval, 17);
    CHECK_EQ(as[0]->live_blocks, 0);
    CHECK(as[0]->blocks.empty());
    CHECK_EQ(indexed(), as[1]->live_blocks + as[2]->live_blocks);
    van_engine_invalidate_code(g.e, g.host(kCode), VAN_GUEST_PAGE_SIZE);
    CHECK_EQ(indexed(), 0);
    CHECK_EQ(run_in(0), t2 + 17);
    CHECK_EQ(run_in(1), t2 + 34);
    van_cpu_set_aspace(g.c, g.as);
    van_aspace_destroy(as[1]);
    van_aspace_destroy(as[2]);
}

namespace {
// An address space whose code page at kCode is another host page.
struct OtherCode {
    Guest* g;
    uint8_t* page;
    static int translate(void* ctx, uint64_t va, uint32_t access, van_page* out) {
        auto* o = static_cast<OtherCode*>(ctx);
        if (va == kCode) {
            out->host = o->page;
            out->prot = VAN_PROT_READ | VAN_PROT_EXEC;
            return 0;
        }
        return Guest::translate(o->g, va, access, out);
    }
};
}  // namespace

TEST(translation_copied_from_another_space) {
    // A space that maps the same host code page at the same PC copies the
    // other space's translations (its own links, the same results); one
    // that maps another host page there translates; invalidating the host
    // page drops both spaces' blocks and the next run translates again.
    Guest g;
    std::vector<uint32_t> c = {
        movz(1, 3),
        bl(4),                // -> f
        subsi(1, 1, 1),       // loop: three calls of f
        bcond(1, -2),         // b.ne -> bl
        svc(0),
        addi(0, 0, 5),        // f: x0 += 5
        ret(),
    };
    g.load(kCode, c);
    const van_mmu_ops ops{&Guest::translate};
    van_aspace* b = van_aspace_create(g.e, &ops, &g);
    auto run_in = [&](van_aspace* as) {
        van_cpu_set_aspace(g.c, as);
        g.st.x[0] = 0;
        CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(g.st.x[0], 15);
    };
    run_in(g.as);
    const van_stats s0 = g.stats();
    CHECK(s0.blocks_translated >= 3);
    CHECK_EQ(s0.blocks_cloned, 0);
    run_in(b);
    const van_stats s1 = g.stats();
    CHECK_EQ(s1.blocks_translated, s0.blocks_translated);
    CHECK_EQ(s1.blocks_cloned, s0.blocks_translated);
    CHECK(s1.links_patched + s1.links_prepatched > s0.links_patched + s0.links_prepatched);  // its own links
    run_in(b);                                   // chained in b now
    CHECK_EQ(g.stats().blocks_cloned, s1.blocks_cloned);

    // another host page with the same code at the same PC: translated
    alignas(VAN_GUEST_PAGE_SIZE) static uint8_t copy[VAN_GUEST_PAGE_SIZE];
    std::memcpy(copy, g.host(kCode), VAN_GUEST_PAGE_SIZE);
    OtherCode oc{&g, copy};
    const van_mmu_ops ops2{&OtherCode::translate};
    van_aspace* other = van_aspace_create(g.e, &ops2, &oc);
    run_in(other);
    const van_stats s2 = g.stats();
    CHECK_EQ(s2.blocks_cloned, s1.blocks_cloned);
    CHECK_EQ(s2.blocks_translated, 2 * s0.blocks_translated);

    // the host page changes: f adds 7 now; both spaces translate again
    const uint32_t add7 = addi(0, 0, 7);
    std::memcpy(g.host(kCode + 4 * 5), &add7, 4);
    van_engine_invalidate_code(g.e, g.host(kCode), VAN_GUEST_PAGE_SIZE);
    for (van_aspace* as : {g.as, b}) {
        van_cpu_set_aspace(g.c, as);
        g.st.x[0] = 0;
        CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(g.st.x[0], 21);
    }
    const van_stats s3 = g.stats();
    CHECK_EQ(s3.blocks_translated, s2.blocks_translated + s0.blocks_translated);
    CHECK_EQ(s3.blocks_cloned, s2.blocks_cloned + s0.blocks_translated);
    van_cpu_set_aspace(g.c, g.as);
    van_aspace_destroy(b);
    van_aspace_destroy(other);
}

TEST(guest_register_18) {
    // Register 18 (the platform register on Darwin hosts) is an ordinary
    // guest register: base with writeback, pair and atomic base, ALU and
    // FP/SIMD moves. Expected values follow the architecture.
    Guest g;
    g.map(kData);
    auto ldst_idx = [](uint32_t size, uint32_t opc, uint32_t rt, uint32_t rn, int32_t imm9, bool pre) {
        return 0x38000000u | (size << 30) | (opc << 22) | ((uint32_t(imm9) & 0x1ff) << 12) |
               ((pre ? 3u : 1u) << 10) | (rn << 5) | rt;
    };
    auto ldstp = [](bool load, bool pre, uint32_t rt, uint32_t rt2, uint32_t rn, int32_t imm) {
        return (pre ? 0xA9800000u : 0xA8800000u) | (load ? 1u << 22 : 0) |
               ((uint32_t(imm / 8) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt;
    };
    std::vector<uint32_t> c;
    li(c, 18, kData + 0x100);
    li(c, 30, 0x1111);
    c.push_back(ldst_idx(3, 0, 30, 18, 8, false));    // str x30, [x18], #8   (shadow call stack push)
    c.push_back(mov(20, 18));                          // x20 = kData + 0x108
    c.push_back(movz(30, 0));
    c.push_back(ldst_idx(3, 1, 30, 18, -8, true));    // ldr x30, [x18, #-8]! (pop)
    li(c, 1, 0xaaaa);
    li(c, 2, 0xbbbb);
    c.push_back(ldstp(false, true, 1, 2, 18, 16));    // stp x1, x2, [x18, #16]!
    c.push_back(mov(21, 18));                          // kData + 0x110
    c.push_back(ldstp(true, false, 3, 4, 18, -16));   // ldp x3, x4, [x18], #-16
    c.push_back(movz(5, 3));
    c.push_back(lse(0, 3, 5, 6, 18));                  // ldadd x5, x6, [x18]
    c.push_back(ldxr(3, 7, 18));                       // ldxr x7, [x18]
    c.push_back(addi(7, 7, 1));
    c.push_back(stxr(3, 8, 7, 18));                    // stxr w8, x7, [x18]
    c.push_back(movz(9, 0x1115));
    c.push_back(movz(10, 0x2222));
    c.push_back(cas(3, 9, 10, 18));                    // cas x9, x10, [x18]
    c.push_back(mov(22, 18));
    c.push_back(movz(11, 3));
    c.push_back(movz(12, 4));
    c.push_back(madd(18, 11, 12, 22));                 // x18 = 3 * 4 + x22
    c.push_back(addi(18, 18, 1));
    c.push_back(0x9E670240u);                          // fmov d0, x18
    c.push_back(movz(18, 0));
    c.push_back(0x9E660012u);                          // fmov x18, d0
    c.push_back(mov(23, 18));
    c.push_back(0x4E181E42u);                          // mov v2.d[1], x18
    c.push_back(0x4E183C58u);                          // mov x24, v2.d[1]
    c.push_back(movz(18, 0));
    c.push_back(cbnz(18, 2));
    c.push_back(movz(25, 1));
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.rd64(kData + 0x100), 0x2222);           // 0x1111 + 3 + 1, then the CAS
    CHECK_EQ(g.st.x[20], kData + 0x108);
    CHECK_EQ(g.st.x[30], 0x1111);
    CHECK_EQ(g.rd64(kData + 0x110), 0xaaaa);
    CHECK_EQ(g.rd64(kData + 0x118), 0xbbbb);
    CHECK_EQ(g.st.x[21], kData + 0x110);
    CHECK_EQ(g.st.x[3], 0xaaaa);
    CHECK_EQ(g.st.x[4], 0xbbbb);
    CHECK_EQ(g.st.x[6], 0x1111);
    CHECK_EQ(g.st.x[7], 0x1115);
    CHECK_EQ(g.st.x[8], 0);
    CHECK_EQ(g.st.x[9], 0x1115);
    CHECK_EQ(g.st.x[22], kData + 0x100);
    CHECK_EQ(g.st.x[23], kData + 0x100 + 13);
    CHECK_EQ(g.st.v[0][0], kData + 0x100 + 13);
    CHECK_EQ(g.st.v[2][1], kData + 0x100 + 13);
    CHECK_EQ(g.st.x[24], kData + 0x100 + 13);
    CHECK_EQ(g.st.x[18], 0);
    CHECK_EQ(g.st.x[25], 1);
}

// The translation cache's block maps (open addressing, deletion by backward
// shift) against a std::map, with keys crowded into few home slots and
// runs that wrap around the end of the table.
TEST(block_map_against_a_reference) {
    van::BlockMap<van::key_of_block> m;
    std::map<uint64_t, van::Block*> ref;
    std::mt19937_64 rng(7);
    std::map<uint64_t, std::unique_ptr<van::Block>> blocks;  // one block per key, the key in it
    auto fake = [&blocks](uint64_t k) {
        auto& b = blocks[k];
        if (!b) {
            b = std::make_unique<van::Block>();
            b->key = k;
        }
        return b.get();
    };
    for (int round = 0; round < 6; ++round) {
        const uint64_t span = round < 3 ? 300 : 40000;  // dense keys: long probe runs
        for (int i = 0; i < 20000; ++i) {
            const uint64_t k = (rng() % span) * (round & 1 ? 4 : 1) | (round == 5 ? (uint64_t(1) << 63) : 0);
            const int op = int(rng() % 3);
            if (op == 0) {
                const bool added = m.insert(fake(k));
                CHECK_EQ(added, ref.emplace(k, fake(k)).second);
            } else if (op == 1) {
                CHECK_EQ(m.erase(k), ref.erase(k) == 1);
            } else {
                auto it = ref.find(k);
                CHECK(m.find(k) == (it == ref.end() ? nullptr : it->second));
            }
        }
        CHECK_EQ(m.size(), ref.size());
        size_t seen = 0;
        bool all = true;
        m.for_each([&](uint64_t k, van::Block* b) {
            seen++;
            auto it = ref.find(k);
            all = all && it != ref.end() && it->second == b;
        });
        CHECK(all);
        CHECK_EQ(seen, ref.size());
        for (const auto& [k, b] : ref) {
            CHECK(m.find(k) == b);
            CHECK(m.find_unlocked(k) == b);
        }
        if (round == 2) {
            m.clear();
            ref.clear();
            CHECK(m.empty());
            CHECK(m.find(1) == nullptr);
            CHECK(m.find_unlocked(1) == nullptr);
            CHECK(!m.erase(1));
            std::vector<van::BlockTable*> old;
            m.take_retired(&old);  // the tables grown out of and the cleared one
            CHECK(!old.empty());
            CHECK(!m.has_retired());
            for (van::BlockTable* t : old) van::BlockTable::destroy(t);
        }
    }
    // every key erased, in a shuffled order
    std::vector<uint64_t> keys;
    for (const auto& [k, b] : ref) keys.push_back(k);
    std::shuffle(keys.begin(), keys.end(), rng);
    for (uint64_t k : keys) {
        CHECK(m.erase(k));
        CHECK(m.find(k) == nullptr);
    }
    CHECK(m.empty());
}

// Lookups without the mutex beside a writer that inserts, erases (moving
// entries back) and grows the table: a lookup returns only the block of the
// key it asked for, and finds keys that stay in the map (a deletion's move
// may hide one from a single probe, so not every probe must).
TEST(block_map_read_beside_changes) {
    van::BlockMap<van::key_of_block> m;
    constexpr uint64_t kKeys = 4096, kPinned = 64;
    std::vector<std::unique_ptr<van::Block>> blocks(kKeys);
    for (uint64_t k = 0; k < kKeys; ++k) {
        blocks[k] = std::make_unique<van::Block>();
        blocks[k]->key = k * 4;  // crowded keys: long probe runs
    }
    for (uint64_t k = 0; k < kPinned; ++k) m.insert(blocks[k].get());
    std::atomic<bool> stop{false};
    std::atomic<uint64_t> wrong{0};
    std::vector<std::thread> readers;
    std::vector<uint64_t> found(3, 0);
    for (int r = 0; r < 3; ++r)
        readers.emplace_back([&, r] {
            std::mt19937_64 rng(uint64_t(r) + 11);
            while (!stop.load(std::memory_order_relaxed)) {
                const uint64_t k = rng() % kKeys;
                van::Block* b = m.find_unlocked(k * 4);
                if (b && b != blocks[k].get()) wrong.fetch_add(1);
                if (k < kPinned && b) found[size_t(r)]++;
            }
        });
    std::mt19937_64 rng(5);
    std::vector<van::BlockTable*> old;
    std::vector<bool> in(kKeys, false);
    for (uint64_t k = 0; k < kPinned; ++k) in[k] = true;
    for (int i = 0; i < 300000; ++i) {
        const uint64_t k = kPinned + rng() % (kKeys - kPinned);
        if (in[k]) m.erase(k * 4);
        else m.insert(blocks[k].get());
        in[k] = !in[k];
        m.take_retired(&old);  // freed once the readers are done
    }
    stop.store(true);
    for (std::thread& t : readers) t.join();
    CHECK_EQ(wrong.load(), 0);
    for (uint64_t n : found) CHECK(n > 0);
    for (uint64_t k = 0; k < kKeys; ++k) CHECK(m.find(k * 4) == (in[k] ? blocks[k].get() : nullptr));
    CHECK(!old.empty());
    for (van::BlockTable* t : old) van::BlockTable::destroy(t);
}

// Pair gadgets: two adjacent entries the bank lists as a pair run as one
// gadget (the second keeps its own entry); results, slow paths, faults in
// either and SP alignment exits are those of the two entries.
TEST(pair_gadgets) {
    CHECK(has_pair("ldrx_off", "ldrx_off"));
    CHECK(has_pair("mov_x", "mov_x"));
    CHECK(has_pair("sub_imm_x", "stpx_off_sp_c"));
    Guest g;
    g.map(kData);
    g.wr64(kData, 0x1111);
    g.wr64(kData + 8, 0x2222);
    std::vector<uint32_t> c;
    li(c, 1, kData);
    const size_t first = c.size();
    c.push_back(madd(10, 10, 10, 10));  // a separator no pair starts or ends with
    c.push_back(ldr_u(3, 2, 1, 0));
    c.push_back(ldr_u(3, 3, 1, 8));
    c.push_back(madd(10, 10, 10, 10));
    c.push_back(mov(4, 2));
    c.push_back(mov(5, 3));
    c.push_back(madd(10, 10, 10, 10));
    c.push_back(subi(31, 31, 16));  // sub sp, sp, #16
    c.push_back(stp_x(2, 3, 31, 0));
    c.push_back(madd(10, 10, 10, 10));
    c.push_back(svc(0));
    g.load(kCode, c);
    const auto raw = block_gadgets(g, kCode + 4 * first, true);
    const std::vector<std::string> want = {"madd_x", "pair_ldrx_off__ldrx_off", "ldrx_off", "madd_x",
                                           "pair_mov_x__mov_x", "mov_x", "madd_x",
                                           "pair_sub_imm_x__stpx_off_sp_c", "stpx_off_sp_c", "madd_x", "exit_insn"};
    CHECK(raw.size() >= want.size());  // then the exit's data word
    for (size_t i = 0; i < want.size() && i < raw.size(); ++i)
        if (raw[i] != want[i]) {
            std::fprintf(stderr, "entry %zu: %s, expected %s\n", i, raw[i].c_str(), want[i].c_str());
            CHECK(false);
        }
    for (int round = 0; round < 2; ++round) {  // cold TLB (the first load's slow path), then warm
        g.st.sp = kData + 0x800;
        g.st.x[2] = g.st.x[3] = g.st.x[4] = g.st.x[5] = 0;
        CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(g.st.x[2], 0x1111);
        CHECK_EQ(g.st.x[3], 0x2222);
        CHECK_EQ(g.st.x[4], 0x1111);
        CHECK_EQ(g.st.x[5], 0x2222);
        CHECK_EQ(g.st.sp, kData + 0x800 - 16);
        CHECK_EQ(g.rd64(kData + 0x800 - 16), 0x1111);
        CHECK_EQ(g.rd64(kData + 0x800 - 8), 0x2222);
    }
    // SP misaligned: the pair's second entry exits at its own instruction,
    // after the first one's effect
    g.st.sp = kData + 0x808;
    CHECK_EQ(g.run(kCode), VAN_EXIT_SP_ALIGNMENT);
    CHECK_EQ(g.st.pc, kCode + 4 * (first + 8));
    CHECK_EQ(g.st.sp, kData + 0x808 - 16);
    // a fault in the second load of a pair, then in the first
    constexpr uint64_t kHole = 0x20000000;
    std::vector<uint32_t> f;
    li(f, 7, kHole);
    const size_t f0 = f.size();
    f.push_back(madd(10, 10, 10, 10));
    f.push_back(ldr_u(3, 2, 1, 0));
    f.push_back(ldr_u(3, 3, 7, 0));
    f.push_back(madd(10, 10, 10, 10));
    f.push_back(ldr_u(3, 4, 7, 0));
    f.push_back(ldr_u(3, 5, 1, 8));
    f.push_back(svc(0));
    g.load(kCode + 0x1000, f);
    const auto rf = block_gadgets(g, kCode + 0x1000 + 4 * f0, true);
    CHECK(rf.size() > 4 && rf[1] == "pair_ldrx_off__ldrx_off" && rf[4] == "pair_ldrx_off__ldrx_off");
    g.st.x[1] = kData;
    g.st.x[2] = g.st.x[3] = g.st.x[4] = g.st.x[5] = 0;
    CHECK_EQ(g.run(kCode + 0x1000), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.st.pc, kCode + 0x1000 + 4 * (f0 + 2));
    CHECK_EQ(g.ex.fault_addr, kHole);
    CHECK_EQ(g.st.x[2], 0x1111);  // the first entry ran
    CHECK_EQ(g.st.x[3], 0);
    g.st.pc = kCode + 0x1000 + 4 * (f0 + 4);  // the next pair: its first load faults
    CHECK_EQ(g.resume(), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.st.pc, kCode + 0x1000 + 4 * (f0 + 4));
    CHECK_EQ(g.st.x[4], 0);
    CHECK_EQ(g.st.x[5], 0);  // the second entry did not run
}
