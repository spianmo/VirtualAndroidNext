// SPDX-License-Identifier: GPL-2.0-or-later
//
// Code identity: the content hash, the block profile with file identity, and
// precompiled code, with a test-only precompiled block that implements its
// guest block natively (this target only; never the engine library).
#include <cstring>
#include <map>
#include <vector>

#include "check.h"
#include "guest.h"

using namespace a64;
using testenv::Guest;

namespace {

constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kCode2 = 0x500000;
constexpr uint64_t kData = 0x10000000;

// ---- profile helpers ------------------------------------------------------------------

std::vector<van_profile_entry> profile(van_engine* e) {
    std::vector<van_profile_entry> v(van_engine_profile_size(e));
    v.resize(van_engine_profile_read(e, 0, v.data(), v.size()));
    return v;
}

// The entry whose words are `words`, or null.
const van_profile_entry* find(const std::vector<van_profile_entry>& v, const std::vector<uint32_t>& words,
                              uint64_t file_id = 0, uint64_t off = 0) {
    for (const van_profile_entry& p : v)
        if (p.nwords == words.size() && std::memcmp(p.words, words.data(), 4 * words.size()) == 0 &&
            p.file_id == file_id && p.file_offset == off)
            return &p;
    return nullptr;
}

van_engine_config profiling() {
    van_engine_config cfg{};
    cfg.flags = VAN_ENGINE_F_PROFILE;
    return cfg;
}

// ---- the test-only precompiled block --------------------------------------------------
//
//   0: add x1, x1, #1
//   1: ldr x2, [x10]
//   2: add x3, x2, x1
//   3: str x3, [x10, #8]
//   4: subs x4, x4, #1
//   5: eor x5, x5, x1
//   6: add x6, x6, x3
//   7: b.ne 9
//   8: add x7, x7, #1
//   9: svc #0            (never covered)
const std::vector<uint32_t> kBlock = {
    addi(1, 1, 1),        ldr_u(3, 2, 10, 0), addr(3, 2, 1),  str_u(3, 3, 10, 8), subsi(4, 4, 1),
    0xCA0100A5u,  // eor x5, x5, x1
    addr(6, 6, 3),        bcond(NE, 2),       addi(7, 7, 1),  svc(0),
};
constexpr uint32_t kSvcIndex = 9;

struct PreCtx {
    int calls = 0;      // entries into the code
    int native = 0;     // instructions it ran
    int fallbacks = 0;  // FALLBACK returns
    int entered[16] = {};
    int stop_at = -1;   // one-shot: return at this instruction boundary
    uint32_t stop_reason = VAN_PRECOMPILED_NEXT;
    van_cpu* post = nullptr;  // at the stop, post VAN_PENDING_KICK to it (an interrupt arriving)
    int uncovered = -1; // an instruction the code leaves to the gadget path
};

bool probe(const van_precompiled_env* env, uint64_t va, uint32_t size, bool write, uint8_t** host) {
    const uint64_t ua = va & 0x00ffffffffffffffull;
    const van_tlb_entry& t = (write ? env->wtlb : env->rtlb)[(ua >> 12) & env->tlb_mask];
    if (t.tag != ((ua + size - 1) & ~uint64_t(0xfff))) return false;
    *host = reinterpret_cast<uint8_t*>(ua + t.addend);
    return true;
}

van_precompiled_ret run_from(van_cpu_state* st, const van_precompiled_env* env, PreCtx* c, uint32_t i) {
    const uint64_t pc0 = st->pc - 4 * uint64_t(i);
    c->calls++;
    c->entered[i]++;
    auto fallback = [&](uint32_t k) {
        c->fallbacks++;
        return van_precompiled_ret{pc0 + 4 * uint64_t(k), VAN_PRECOMPILED_FALLBACK};
    };
    for (;; ++i) {
        if (c->stop_at == int(i)) {
            c->stop_at = -1;
            if (c->post) van_cpu_post(c->post, VAN_PENDING_KICK);  // async-signal-safe
            if (c->stop_reason == VAN_PRECOMPILED_FALLBACK) c->fallbacks++;
            return {pc0 + 4 * uint64_t(i), c->stop_reason};
        }
        if (c->uncovered == int(i)) return fallback(i);
        switch (i) {
        case 0: st->x[1] += 1; break;
        case 1: {
            uint8_t* h;
            if (!probe(env, st->x[10], 8, false, &h)) return fallback(i);
            std::memcpy(&st->x[2], h, 8);
            break;
        }
        case 2: st->x[3] = st->x[2] + st->x[1]; break;
        case 3: {
            uint8_t* h;
            if (!probe(env, st->x[10] + 8, 8, true, &h)) return fallback(i);
            std::memcpy(h, &st->x[3], 8);
            break;
        }
        case 4: {
            const uint64_t a = st->x[4], r = a - 1;
            const uint64_t n = r >> 63, z = r == 0, cf = a >= 1, v = ((a ^ 1) & (a ^ r)) >> 63;
            st->x[4] = r;
            st->pstate = (st->pstate & ~0xf0000000ull) | (n << 31) | (z << 30) | (cf << 29) | (v << 28);
            break;
        }
        case 5: st->x[5] ^= st->x[1]; break;
        case 6: st->x[6] += st->x[3]; break;
        case 7:
            if (!(st->pstate & (1ull << 30))) {
                c->native++;
                return {pc0 + 4 * 9, VAN_PRECOMPILED_NEXT};
            }
            break;
        case 8: st->x[7] += 1; break;
        default: return fallback(i);  // the SVC
        }
        c->native++;
    }
}

template <uint32_t I>
van_precompiled_ret entry(van_cpu_state* st, const van_precompiled_env* env, void* ctx) {
    return run_from(st, env, static_cast<PreCtx*>(ctx), I);
}

const van_precompiled_fn kEntries[10] = {entry<0>, entry<1>, entry<2>, entry<3>, entry<4>,
                                         entry<5>, entry<6>, entry<7>, entry<8>, nullptr};

uint64_t register_block(van_engine* e, PreCtx* ctx, const van_precompiled_fn* entries = kEntries) {
    van_precompiled_block b{};
    b.hash = van_code_hash(kBlock.data(), kBlock.size());
    b.words = kBlock.data();
    b.nwords = uint32_t(kBlock.size());
    b.entries = entries;
    b.ctx = ctx;
    return van_engine_register_precompiled(e, &b);
}

// The block's machine: code at kCode (and kCode2), data at kData.
struct Machine {
    Guest g;
    explicit Machine(const van_engine_config* cfg = nullptr, uint32_t data_prot = VAN_PROT_READ | VAN_PROT_WRITE)
        : g(cfg) {
        g.load(kCode, kBlock);
        g.map(kData, data_prot);
        g.wr64(kData, 100);
    }
    void set(uint64_t x4) {
        van_cpu_state_init(&g.st);
        for (uint32_t r = 0; r < 31; ++r) g.st.x[r] = 0x1000 + 17 * r;
        g.st.x[4] = x4;
        g.st.x[10] = kData;
        g.st.pstate = 0x30000000;  // C and V set: the code must replace them
    }
};

// Registers, NZCV, the exit and the stored word must be equal.
void same(Machine& a, Machine& b) {
    for (uint32_t r = 0; r < 31; ++r) CHECK_EQ(a.g.st.x[r], b.g.st.x[r]);
    CHECK_EQ(a.g.st.sp, b.g.st.sp);
    CHECK_EQ(a.g.st.pc, b.g.st.pc);
    CHECK_EQ(a.g.st.pstate, b.g.st.pstate);
    CHECK_EQ(a.g.ex.kind, b.g.ex.kind);
    CHECK_EQ(a.g.ex.pc, b.g.ex.pc);
    CHECK_EQ(a.g.ex.fault_addr, b.g.ex.fault_addr);
    CHECK_EQ(a.g.ex.access, b.g.ex.access);
    CHECK_EQ(a.g.ex.fault, b.g.ex.fault);
    CHECK_EQ(a.g.ex.esr, b.g.ex.esr);
    if (a.g.host(kData) && b.g.host(kData)) CHECK_EQ(a.g.rd64(kData + 8), b.g.rd64(kData + 8));
}

}  // namespace

// ---- content hash ---------------------------------------------------------------------

TEST(code_hash_vectors) {
    // Fixed values: engine/tools/van_hotset.py checks the same ones.
    const uint32_t w[3] = {0xd503201fu, 0x91000421u, 0xd65f03c0u};
    CHECK_EQ(van_code_hash(w, 0), 0xb6e87bd24960fc68ull);
    CHECK_EQ(van_code_hash(w, 1), 0xd95fb0791dda279full);
    CHECK_EQ(van_code_hash(w, 3), 0x25babddfdc54836full);
    CHECK(van_code_hash(w, 2) != van_code_hash(w + 1, 2));
    const uint32_t a[2] = {1, 0}, b[2] = {0, 1};
    CHECK(van_code_hash(a, 2) != van_code_hash(b, 2));
    CHECK(van_code_hash(a, 1) != van_code_hash(a, 2));  // the length is part of it
}

// ---- profile --------------------------------------------------------------------------

TEST(profile_off_by_default) {
    Guest g;
    g.load(kCode, {movz(0, 3), addi(1, 1, 1), subsi(0, 0, 1), bcond(NE, -2), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(van_engine_profile_size(g.e), 0);
    van_profile_entry p{};
    CHECK_EQ(van_engine_profile_read(g.e, 0, &p, 1), 0);
}

TEST(profile_counts_blocks) {
    const van_engine_config cfg = profiling();
    Guest g(&cfg);
    const std::vector<uint32_t> code = {movz(0, 5), addi(1, 1, 1), subsi(0, 0, 1), bcond(NE, -2), svc(0)};
    g.load(kCode, code);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[1], 5);
    auto v = profile(g.e);
    CHECK_EQ(v.size(), 2);
    const van_profile_entry* a = find(v, code);                                   // entered once
    const van_profile_entry* b = find(v, {code.begin() + 1, code.end()});         // the loop body
    CHECK(a && b);
    if (a && b) {
        CHECK_EQ(a->count, 1);
        CHECK_EQ(b->count, 4);
        CHECK_EQ(a->hash, van_code_hash(code.data(), code.size()));
        CHECK_EQ(a->file_id, 0);
        CHECK_EQ(b->nwords, 4);
    }
    // Chained entries count too: run again through the linked blocks.
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    v = profile(g.e);
    CHECK_EQ(v.size(), 2);
    if (const van_profile_entry* p = find(v, {code.begin() + 1, code.end()})) CHECK_EQ(p->count, 8);
    // Reset zeroes the counts and keeps the entries.
    van_engine_profile_reset(g.e);
    v = profile(g.e);
    CHECK_EQ(v.size(), 2);
    for (const auto& p : v) CHECK_EQ(p.count, 0);
    van_profile_entry p{};
    CHECK_EQ(van_engine_profile_read(g.e, 2, &p, 1), 0);
    CHECK_EQ(van_engine_profile_read(g.e, 1, &p, 1), 1);
    // Single steps are not counted.
    g.st.pc = kCode;
    CHECK_EQ(van_run_step(g.c, &g.st, &g.ex), VAN_EXIT_BUDGET);
    CHECK_EQ(van_engine_profile_size(g.e), 2);
    for (const auto& q : profile(g.e)) CHECK_EQ(q.count, 0);
}

TEST(profile_shares_entries_by_content) {
    const van_engine_config cfg = profiling();
    Guest g(&cfg);
    const std::vector<uint32_t> code = {addi(1, 1, 1), svc(0)};
    g.load(kCode, code);
    g.load(kCode2 + 0x40, code);  // the same words elsewhere
    // A second address space of the same engine runs the same words too.
    const van_mmu_ops ops{&Guest::translate};
    van_aspace* as2 = van_aspace_create(g.e, &ops, &g);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.run(kCode2 + 0x40), VAN_EXIT_SYSCALL);
    van_cpu_set_aspace(g.c, as2);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    van_cpu_set_aspace(g.c, g.as);
    auto v = profile(g.e);
    CHECK_EQ(v.size(), 1);
    if (const van_profile_entry* p = find(v, code)) CHECK_EQ(p->count, 3);
    // In a declared file mapping the entry carries the file and the offset.
    CHECK_EQ(van_aspace_map_file(g.as, kCode, VAN_GUEST_PAGE_SIZE, 0xf11e, 0x3000), 0);
    CHECK_EQ(van_aspace_map_file(as2, kCode2, VAN_GUEST_PAGE_SIZE, 0xf11e, 0x2fc0), 0);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    van_cpu_set_aspace(g.c, as2);
    CHECK_EQ(g.run(kCode2 + 0x40), VAN_EXIT_SYSCALL);  // same file offset 0x3000
    van_cpu_set_aspace(g.c, g.as);
    v = profile(g.e);
    CHECK_EQ(v.size(), 2);
    if (const van_profile_entry* p = find(v, code, 0xf11e, 0x3000)) CHECK_EQ(p->count, 2);
    else CHECK(false);
    if (const van_profile_entry* p = find(v, code)) CHECK_EQ(p->count, 3);
    van_cpu_set_aspace(g.c, nullptr);
    van_aspace_destroy(as2);
}

TEST(profile_file_ranges) {
    const van_engine_config cfg = profiling();
    Guest g(&cfg);
    const uint64_t base = 0x800000;
    // One block at offset 0x100 of each of four pages.
    std::vector<uint32_t> code[4];
    for (uint32_t k = 0; k < 4; ++k) {
        code[k] = {movz(1, 10 + k), svc(0)};
        g.load(base + k * VAN_GUEST_PAGE_SIZE + 0x100, code[k]);
    }
    auto run_all = [&] {
        for (uint32_t k = 0; k < 4; ++k) CHECK_EQ(g.run(base + k * VAN_GUEST_PAGE_SIZE + 0x100), VAN_EXIT_SYSCALL);
    };
    CHECK_EQ(van_aspace_map_file(g.as, base, 4 * VAN_GUEST_PAGE_SIZE, 0xa, 0x10000), 0);
    // A second file over pages 1 and 2 splits the first; unmapping page 2
    // leaves page 2 anonymous.
    CHECK_EQ(van_aspace_map_file(g.as, base + VAN_GUEST_PAGE_SIZE, 2 * VAN_GUEST_PAGE_SIZE - 100, 0xb, 0x0), 0);
    van_aspace_unmap_file(g.as, base + 2 * VAN_GUEST_PAGE_SIZE, VAN_GUEST_PAGE_SIZE);
    run_all();
    auto v = profile(g.e);
    CHECK_EQ(v.size(), 4);
    CHECK(find(v, code[0], 0xa, 0x10100) != nullptr);
    CHECK(find(v, code[1], 0xb, 0x100) != nullptr);
    CHECK(find(v, code[2]) != nullptr);
    CHECK(find(v, code[3], 0xa, 0x13100) != nullptr);
    // A declaration drops the translations in its range: page 3 gets the
    // new identity at once, the other pages keep theirs.
    const uint64_t inval = g.stats().blocks_invalidated;
    CHECK_EQ(van_aspace_map_file(g.as, base + 3 * VAN_GUEST_PAGE_SIZE, 1, 0xc, 0x0), 0);
    CHECK_EQ(g.stats().blocks_invalidated, inval + 1);
    run_all();
    v = profile(g.e);
    CHECK_EQ(v.size(), 5);
    CHECK(find(v, code[3], 0xc, 0x100) != nullptr);
    if (const van_profile_entry* p = find(v, code[0], 0xa, 0x10100)) CHECK_EQ(p->count, 2);
    // Unmapping everything (tagged, past the top) leaves every page anonymous.
    van_aspace_unmap_file(g.as, 0xff00000000000000ull, UINT64_MAX);
    run_all();
    v = profile(g.e);
    CHECK_EQ(v.size(), 8);  // pages 0, 1 and 3 get anonymous entries (2 has one already)
    for (uint32_t k = 0; k < 4; ++k) CHECK(find(v, code[k]) != nullptr);
    // Malformed declarations.
    CHECK_EQ(van_aspace_map_file(g.as, base + 1, VAN_GUEST_PAGE_SIZE, 0xa, 0), -1);
    CHECK_EQ(van_aspace_map_file(g.as, base, VAN_GUEST_PAGE_SIZE, 0, 0), -1);
    CHECK_EQ(van_aspace_map_file(g.as, base, 0, 0xa, 0), -1);
    CHECK_EQ(van_aspace_map_file(g.as, (1ull << 56) - VAN_GUEST_PAGE_SIZE, 2 * VAN_GUEST_PAGE_SIZE, 0xa, 0), -1);
}

// ---- precompiled code -----------------------------------------------------------------

TEST(precompiled_registration_rules) {
    Guest g;
    PreCtx ctx;
    van_precompiled_block b{};
    b.hash = van_code_hash(kBlock.data(), kBlock.size());
    b.words = kBlock.data();
    b.nwords = uint32_t(kBlock.size());
    b.entries = kEntries;
    b.ctx = &ctx;
    van_precompiled_block bad = b;
    bad.hash ^= 1;
    CHECK_EQ(van_engine_register_precompiled(g.e, &bad), 0);
    bad = b;
    bad.nwords = 0;
    CHECK_EQ(van_engine_register_precompiled(g.e, &bad), 0);
    bad = b;
    bad.flags = 1;
    CHECK_EQ(van_engine_register_precompiled(g.e, &bad), 0);
    const van_precompiled_fn none[10] = {};
    bad = b;
    bad.entries = none;
    CHECK_EQ(van_engine_register_precompiled(g.e, &bad), 0);
    const uint64_t h1 = van_engine_register_precompiled(g.e, &b);
    const uint64_t h2 = van_engine_register_precompiled(g.e, &b);
    CHECK(h1 != 0 && h2 != 0 && h1 != h2);
    van_engine_unregister_precompiled(g.e, h1);
    van_engine_unregister_precompiled(g.e, h1);  // twice: nothing
    van_engine_unregister_precompiled(g.e, 0);
}

TEST(precompiled_matches_gadget_path) {
    for (const uint64_t x4 : {1ull, 5ull, 0ull}) {  // b.ne not taken, taken, taken with a borrow
        Machine ref, pre;
        PreCtx ctx;
        CHECK(register_block(pre.g.e, &ctx) != 0);
        ref.set(x4);
        pre.set(x4);
        CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(kCode), VAN_EXIT_SYSCALL);
        same(ref, pre);
        // Cold TLBs: entry 0 runs one instruction, misses on the load, and the
        // block at 1 misses again and runs its gadget stream.
        CHECK_EQ(ctx.calls, 2);
        CHECK_EQ(ctx.native, 1);
        CHECK_EQ(ctx.entered[0], 1);
        CHECK_EQ(ctx.entered[1], 1);
        CHECK(pre.g.stats().blocks_precompiled >= 2);
        // Warm TLBs: the whole block runs natively up to the SVC.
        const int native = ctx.native;
        ref.set(x4);
        pre.set(x4);
        CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(kCode), VAN_EXIT_SYSCALL);
        same(ref, pre);
        CHECK_EQ(ctx.native - native, x4 == 1 ? 9 : 8);
        CHECK_EQ(ctx.entered[0], 2);
    }
}

TEST(precompiled_exit_at_every_boundary) {
    for (const uint32_t reason : {VAN_PRECOMPILED_NEXT, VAN_PRECOMPILED_FALLBACK}) {
        for (int k = 0; k <= int(kSvcIndex); ++k) {
            Machine ref, pre;
            PreCtx ctx;
            register_block(pre.g.e, &ctx);
            for (int warm = 0; warm < 2; ++warm) {  // the second run has warm TLBs
                ref.set(1);
                pre.set(1);
                if (warm) {
                    ctx.stop_at = k;
                    ctx.stop_reason = reason;
                }
                CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
                CHECK_EQ(pre.g.run(kCode), VAN_EXIT_SYSCALL);
                same(ref, pre);
            }
            CHECK_EQ(ctx.stop_at, -1);  // the boundary was reached
        }
    }
}

TEST(precompiled_entry_at_any_pc) {
    for (uint32_t k = 0; k <= kSvcIndex; ++k) {
        Machine ref, pre;
        PreCtx ctx;
        register_block(pre.g.e, &ctx);
        for (int warm = 0; warm < 2; ++warm) {
            ref.set(1);
            pre.set(1);
            CHECK_EQ(ref.g.run(kCode + 4 * k), VAN_EXIT_SYSCALL);
            CHECK_EQ(pre.g.run(kCode + 4 * k), VAN_EXIT_SYSCALL);
            same(ref, pre);
        }
        // The block at k enters the code at k; the SVC has no entry.
        CHECK_EQ(ctx.entered[k], k == kSvcIndex ? 0 : 2);
    }
    // The same words at another address match too.
    Machine ref, pre;
    ref.g.load(kCode2 + 0x80, kBlock);
    pre.g.load(kCode2 + 0x80, kBlock);
    PreCtx ctx;
    register_block(pre.g.e, &ctx);
    for (int warm = 0; warm < 2; ++warm) {
        ref.set(5);
        pre.set(5);
        CHECK_EQ(ref.g.run(kCode2 + 0x80), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(kCode2 + 0x80), VAN_EXIT_SYSCALL);
        same(ref, pre);
    }
    CHECK_EQ(ctx.entered[0], 2);
}

TEST(precompiled_uncovered_instruction_falls_back) {
    // Entry 5 missing and the code leaving instruction 5 to the gadget path:
    // the block at 5 runs on gadgets to its end.
    van_precompiled_fn entries[10];
    std::memcpy(entries, kEntries, sizeof entries);
    entries[5] = nullptr;
    Machine ref, pre;
    PreCtx ctx;
    ctx.uncovered = 5;
    CHECK(register_block(pre.g.e, &ctx, entries) != 0);
    for (int warm = 0; warm < 2; ++warm) {
        ref.set(1);
        pre.set(1);
        CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(kCode), VAN_EXIT_SYSCALL);
        same(ref, pre);
    }
    CHECK_EQ(ctx.entered[5], 0);
    CHECK_EQ(ctx.entered[6], 0);
    // Entering at 6 uses the code again.
    ref.set(1);
    pre.set(1);
    CHECK_EQ(ref.g.run(kCode + 24), VAN_EXIT_SYSCALL);
    CHECK_EQ(pre.g.run(kCode + 24), VAN_EXIT_SYSCALL);
    same(ref, pre);
    CHECK_EQ(ctx.entered[6], 1);
}

TEST(precompiled_precise_faults) {
    // The load faults: unmapped data. The fault is the gadget path's, at the
    // load, with instruction 0's effect and nothing after it.
    {
        Machine ref, pre;
        PreCtx ctx;
        register_block(pre.g.e, &ctx);
        for (int warm = 0; warm < 2; ++warm) {
            ref.set(1);
            pre.set(1);
            ref.g.st.x[10] = pre.g.st.x[10] = 0x20000000;
            CHECK_EQ(ref.g.run(kCode), VAN_EXIT_PAGE_FAULT);
            CHECK_EQ(pre.g.run(kCode), VAN_EXIT_PAGE_FAULT);
            same(ref, pre);
            CHECK_EQ(pre.g.ex.pc, kCode + 4);
            CHECK_EQ(pre.g.ex.fault_addr, 0x20000000);
            CHECK_EQ(pre.g.st.x[1], 0x1000 + 17 + 1);
            CHECK_EQ(pre.g.st.x[2], 0x1000 + 17 * 2);
        }
        CHECK(ctx.native >= 2);  // instruction 0, natively, in both runs
    }
    // The store faults: read-only data. With warm TLBs the code runs 0..2
    // natively and falls back at the store, which the gadget path faults.
    {
        Machine ref(nullptr, VAN_PROT_READ), pre(nullptr, VAN_PROT_READ);
        PreCtx ctx;
        register_block(pre.g.e, &ctx);
        for (int warm = 0; warm < 2; ++warm) {
            ref.set(1);
            pre.set(1);
            const int native = ctx.native;
            CHECK_EQ(ref.g.run(kCode), VAN_EXIT_PAGE_FAULT);
            CHECK_EQ(pre.g.run(kCode), VAN_EXIT_PAGE_FAULT);
            same(ref, pre);
            CHECK_EQ(pre.g.ex.pc, kCode + 12);
            CHECK_EQ(pre.g.ex.access, VAN_ACCESS_WRITE);
            CHECK_EQ(pre.g.ex.fault, VAN_FAULT_PERMISSION);
            CHECK_EQ(pre.g.st.x[3], 100 + 0x1000 + 17 + 1);  // instruction 2 ran
            CHECK_EQ(pre.g.st.x[4], 1);                       // instruction 4 did not
            CHECK_EQ(pre.g.rd64(kData + 8), 0);
            if (warm) CHECK_EQ(ctx.native - native, 3);
        }
    }
}

TEST(precompiled_dropped_with_stale_code) {
    Machine ref, pre;
    PreCtx ctx;
    const uint64_t handle = register_block(pre.g.e, &ctx);
    // A guest IC IVAU of the code page from another page.
    const std::vector<uint32_t> ivau = {ic_ivau(11), svc(0)};
    ref.g.load(kCode2, ivau);
    pre.g.load(kCode2, ivau);
    auto both = [&](uint64_t pc) {
        ref.set(1);
        pre.set(1);
        ref.g.st.x[11] = pre.g.st.x[11] = kCode;
        CHECK_EQ(ref.g.run(pc), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(pc), VAN_EXIT_SYSCALL);
        same(ref, pre);
    };
    both(kCode);
    both(kCode);
    const int calls = ctx.calls;
    CHECK(calls >= 3);
    // New code at instruction 0 (add #2), then IC IVAU: the new words do not
    // match, the gadget path runs them.
    const uint32_t add2 = addi(1, 1, 2);
    std::memcpy(ref.g.host(kCode), &add2, 4);
    std::memcpy(pre.g.host(kCode), &add2, 4);
    both(kCode2);
    both(kCode);
    CHECK_EQ(pre.g.st.x[1], 0x1000 + 17 + 2);
    CHECK_EQ(ctx.calls, calls);
    // The old words again, with the frame invalidated from the host: matched
    // again by content.
    std::memcpy(ref.g.host(kCode), &kBlock[0], 4);
    std::memcpy(pre.g.host(kCode), &kBlock[0], 4);
    van_engine_invalidate_code(ref.g.e, ref.g.host(kCode), VAN_GUEST_PAGE_SIZE);
    van_engine_invalidate_code(pre.g.e, pre.g.host(kCode), VAN_GUEST_PAGE_SIZE);
    both(kCode);
    CHECK_EQ(ctx.calls, calls + 1);
    // Unregistered: the translations that used it are dropped.
    const uint64_t inval = pre.g.stats().blocks_invalidated;
    van_engine_unregister_precompiled(pre.g.e, handle);
    CHECK(pre.g.stats().blocks_invalidated > inval);
    both(kCode);
    both(kCode + 8);
    CHECK_EQ(ctx.calls, calls + 1);
}

TEST(precompiled_needs_the_whole_suffix) {
    // Blocks cut at four instructions ([0, 4), [4, 8)) are no suffix of the
    // registration, and the taken branch skips [8, 10), which is one.
    van_engine_config cfg{};
    cfg.max_block_insns = 4;
    Machine ref(&cfg), pre(&cfg);
    PreCtx ctx;
    register_block(pre.g.e, &ctx);
    for (int warm = 0; warm < 2; ++warm) {
        ref.set(5);
        pre.set(5);
        CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(kCode), VAN_EXIT_SYSCALL);
        same(ref, pre);
    }
    CHECK_EQ(ctx.calls, 0);
    CHECK_EQ(pre.g.stats().blocks_precompiled, 0);
}

TEST(precompiled_with_profile_and_budget) {
    const van_engine_config cfg = profiling();
    Machine ref, pre(&cfg);
    PreCtx ctx;
    register_block(pre.g.e, &ctx);
    for (int warm = 0; warm < 2; ++warm) {
        ref.set(1);
        pre.set(1);
        CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(kCode), VAN_EXIT_SYSCALL);
        same(ref, pre);
    }
    auto v = profile(pre.g.e);
    if (const van_profile_entry* p = find(v, kBlock)) CHECK_EQ(p->count, 2);
    else CHECK(false);
    // An interrupt that arrives while the code runs is seen at the
    // transition after it returns.
    pre.set(5);
    ctx.stop_at = 4;
    ctx.post = pre.g.c;
    CHECK_EQ(pre.g.run(kCode), VAN_EXIT_IRQ);
    van_cpu_clear(pre.g.c, VAN_PENDING_KICK);
    CHECK_EQ(pre.g.st.pc, kCode + 16);
    CHECK_EQ(pre.g.st.x[1], 0x1000 + 17 + 1);
    CHECK_EQ(pre.g.st.x[4], 5);
    // A budget of one: the block at 4 runs (natively, up to the taken
    // branch) and the budget stops the run at its target.
    const int entered4 = ctx.entered[4];
    CHECK_EQ(pre.g.resume(1), VAN_EXIT_BUDGET);
    CHECK_EQ(pre.g.st.pc, kCode + 36);
    CHECK_EQ(ctx.entered[4], entered4 + 1);
    CHECK_EQ(pre.g.resume(), VAN_EXIT_SYSCALL);
    ref.set(5);
    CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
    same(ref, pre);
}
