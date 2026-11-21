// SPDX-License-Identifier: GPL-2.0-or-later
//
// Code identity: the content hash, the block profile with file identity, and
// precompiled code, with test-only precompiled blocks that implement their
// guest blocks natively (this target only; never the engine library).
// Expected guest states are worked out from the architecture; the gadget
// path's results are compared as well.
#include <csignal>
#include <cstring>
#include <iterator>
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

// The count of that entry; kMissing when there is none.
constexpr uint64_t kMissing = ~uint64_t(0);
uint64_t count(const std::vector<van_profile_entry>& v, const std::vector<uint32_t>& words, uint64_t file_id = 0,
               uint64_t off = 0) {
    const van_profile_entry* p = find(v, words, file_id, off);
    return p ? p->count : kMissing;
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
    van_cpu* cpu = nullptr;   // the vCPU running the code (for the interrupt)
    bool interrupt = false;   // at the stop, a signal whose handler posts VAN_PENDING_KICK arrives
    bool saw_pending = false; // *env->pending was set when the code returned after it
    int uncovered = -1; // an instruction the code leaves to the gadget path
};

// An interrupt arriving while precompiled code runs: a signal on the vCPU's
// thread whose handler posts to the vCPU (the code itself calls no van_*).
van_cpu* g_kick_target = nullptr;
void kick_handler(int) { van_cpu_post(g_kick_target, VAN_PENDING_KICK); }

void interrupt_now(van_cpu* c) {
    struct sigaction sa{}, old{};
    sa.sa_handler = kick_handler;
    sigemptyset(&sa.sa_mask);
    g_kick_target = c;
    sigaction(SIGUSR2, &sa, &old);
    raise(SIGUSR2);  // delivered before raise() returns
    sigaction(SIGUSR2, &old, nullptr);
    g_kick_target = nullptr;
}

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
            if (c->interrupt) {
                interrupt_now(c->cpu);
                c->saw_pending = (__atomic_load_n(env->pending, __ATOMIC_ACQUIRE) & VAN_PENDING_KICK) != 0;
            }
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
        g.wr64(kData, 100);
        g.wr64(kData + 8, 0);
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

// ---- expected results, from the architecture ------------------------------------------
//
// The state after kBlock ran at `base` from Machine::set(x4)'s state, entered
// at instruction `from` and stopped before instruction `until` (kSvcIndex + 1:
// after the SVC), with `imm0` as instruction 0's immediate.
struct Want {
    uint64_t x[31];
    uint64_t pstate;
    uint64_t stored;  // the word at kData + 8
    uint64_t pc;      // st.pc (and ex.pc) at the exit
};

// NZCV of SUBS x4, x4, #1, spelled out for the values the tests use.
uint64_t subs1_nzcv(uint64_t x4) {
    switch (x4) {
    case 0: return 0x8;  // -1: N, a borrow (C clear)
    case 1: return 0x6;  // 0: Z, no borrow (C)
    case 5: return 0x2;  // 4: no borrow (C)
    default: CHECK(false); return 0;
    }
}

Want arch(uint64_t base, uint64_t x4, uint32_t from, uint32_t until = kSvcIndex + 1, uint64_t imm0 = 1) {
    Want w{};
    for (uint32_t r = 0; r < 31; ++r) w.x[r] = 0x1000 + 17 * r;
    w.x[4] = x4;
    w.x[10] = kData;
    uint64_t nzcv = 0x3;  // set(): C and V
    uint32_t i = from;
    while (i < until) {
        switch (i) {
        case 0: w.x[1] += imm0; break;                     // add x1, x1, #imm0
        case 1: w.x[2] = 100; break;                       // ldr x2, [x10]
        case 2: w.x[3] = w.x[2] + w.x[1]; break;           // add x3, x2, x1
        case 3: w.stored = w.x[3]; break;                  // str x3, [x10, #8]
        case 4: nzcv = subs1_nzcv(w.x[4]); w.x[4] -= 1; break;  // subs x4, x4, #1
        case 5: w.x[5] ^= w.x[1]; break;                   // eor x5, x5, x1
        case 6: w.x[6] += w.x[3]; break;                   // add x6, x6, x3
        case 7:                                            // b.ne 9
            if (!(nzcv & 0x4)) {
                i = 9;
                continue;
            }
            break;
        case 8: w.x[7] += 1; break;                        // add x7, x7, #1
        default: break;                                    // svc #0
        }
        ++i;
    }
    w.pstate = nzcv << 28;
    w.pc = base + 4 * uint64_t(i);
    return w;
}

// Registers, NZCV, the PC and the data words equal w.
void expect_state(Machine& m, const Want& w) {
    for (uint32_t r = 0; r < 31; ++r) CHECK_EQ(m.g.st.x[r], w.x[r]);
    CHECK_EQ(m.g.st.sp, 0);
    CHECK_EQ(m.g.st.pc, w.pc);
    CHECK_EQ(m.g.st.pstate, w.pstate);
    CHECK_EQ(m.g.rd64(kData), 100);
    CHECK_EQ(m.g.rd64(kData + 8), w.stored);
}

// The run ended at the SVC, in the state w.
void expect_arch(Machine& m, const Want& w) {
    expect_state(m, w);
    CHECK_EQ(m.g.ex.kind, VAN_EXIT_SYSCALL);
    CHECK_EQ(m.g.ex.pc, w.pc);
    CHECK_EQ(m.g.ex.esr, 0x56000000);  // EC 0x15 (SVC from AArch64), IL, imm16 0
}

// Both machines against the architecture, then against each other.
void expect_both(Machine& ref, Machine& pre, const Want& w) {
    expect_arch(ref, w);
    expect_arch(pre, w);
    same(ref, pre);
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
    CHECK_EQ(count(v, {code.begin() + 1, code.end()}), 8);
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
    CHECK_EQ(count(v, code), 3);
    // In a declared file mapping the entry carries the file and the offset.
    CHECK_EQ(van_aspace_map_file(g.as, kCode, VAN_GUEST_PAGE_SIZE, 0xf11e, 0x3000), 0);
    CHECK_EQ(van_aspace_map_file(as2, kCode2, VAN_GUEST_PAGE_SIZE, 0xf11e, 0x2fc0), 0);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    van_cpu_set_aspace(g.c, as2);
    CHECK_EQ(g.run(kCode2 + 0x40), VAN_EXIT_SYSCALL);  // same file offset 0x3000
    van_cpu_set_aspace(g.c, g.as);
    v = profile(g.e);
    CHECK_EQ(v.size(), 2);
    CHECK_EQ(count(v, code, 0xf11e, 0x3000), 2);
    CHECK_EQ(count(v, code), 3);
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
    CHECK_EQ(count(v, code[0], 0xa, 0x10100), 2);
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
    // The model against values worked out by hand: with x4 = 1 the b.ne falls through.
    const Want w = arch(kCode, 1, 0);
    CHECK_EQ(w.x[1], 0x1012);
    CHECK_EQ(w.x[2], 100);
    CHECK_EQ(w.x[3], 0x1076);
    CHECK_EQ(w.stored, 0x1076);
    CHECK_EQ(w.x[4], 0);
    CHECK_EQ(w.pstate, 0x60000000);
    CHECK_EQ(w.x[5], 0x47);
    CHECK_EQ(w.x[6], 0x20dc);
    CHECK_EQ(w.x[7], 0x1078);
    CHECK_EQ(w.pc, kCode + 40);
    CHECK_EQ(arch(kCode, 5, 0).x[7], 0x1077);  // taken: instruction 8 skipped
    for (const uint64_t x4 : {1ull, 5ull, 0ull}) {  // b.ne not taken, taken, taken with a borrow
        Machine ref, pre;
        PreCtx ctx;
        CHECK(register_block(pre.g.e, &ctx) != 0);
        ref.set(x4);
        pre.set(x4);
        CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(kCode), VAN_EXIT_SYSCALL);
        expect_both(ref, pre, arch(kCode, x4, 0));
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
        expect_both(ref, pre, arch(kCode, x4, 0));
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
                expect_both(ref, pre, arch(kCode, 1, 0));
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
            expect_both(ref, pre, arch(kCode, 1, k));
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
        expect_both(ref, pre, arch(kCode2 + 0x80, 5, 0));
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
        expect_both(ref, pre, arch(kCode, 1, 0));
    }
    CHECK_EQ(ctx.entered[5], 0);
    CHECK_EQ(ctx.entered[6], 0);
    // Entering at 6 uses the code again.
    ref.set(1);
    pre.set(1);
    CHECK_EQ(ref.g.run(kCode + 24), VAN_EXIT_SYSCALL);
    CHECK_EQ(pre.g.run(kCode + 24), VAN_EXIT_SYSCALL);
    expect_both(ref, pre, arch(kCode, 1, 6));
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
            Want w = arch(kCode, 1, 0, 1);  // instruction 0 ran, the load did not
            w.x[10] = 0x20000000;
            for (Machine* m : {&ref, &pre}) {
                expect_state(*m, w);
                CHECK_EQ(m->g.ex.pc, kCode + 4);
                CHECK_EQ(m->g.ex.fault_addr, 0x20000000);
                CHECK_EQ(m->g.ex.access, VAN_ACCESS_READ);
                CHECK_EQ(m->g.ex.fault, VAN_FAULT_TRANSLATION);
                CHECK_EQ(m->g.ex.esr >> 26, 0x24);      // data abort from a lower EL
                CHECK_EQ((m->g.ex.esr >> 6) & 1, 0);    // WnR: a read
                CHECK_EQ(m->g.ex.esr & 0x3f, 0x07);     // translation fault, level 3
            }
            same(ref, pre);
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
            const Want w = arch(kCode, 1, 0, 3);  // instructions 0..2 ran, the store did not
            for (Machine* m : {&ref, &pre}) {
                expect_state(*m, w);
                CHECK_EQ(m->g.ex.pc, kCode + 12);
                CHECK_EQ(m->g.ex.fault_addr, kData + 8);
                CHECK_EQ(m->g.ex.access, VAN_ACCESS_WRITE);
                CHECK_EQ(m->g.ex.fault, VAN_FAULT_PERMISSION);
                CHECK_EQ(m->g.ex.esr >> 26, 0x24);
                CHECK_EQ((m->g.ex.esr >> 6) & 1, 1);    // WnR: a write
                CHECK_EQ(m->g.ex.esr & 0x3f, 0x0f);     // permission fault, level 3
            }
            same(ref, pre);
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
    // Runs both from pc (kBlock with imm0 as instruction 0's immediate, or the IC IVAU block).
    auto both = [&](uint64_t pc, uint64_t imm0 = 1) {
        ref.set(1);
        pre.set(1);
        ref.g.st.x[11] = pre.g.st.x[11] = kCode;
        CHECK_EQ(ref.g.run(pc), VAN_EXIT_SYSCALL);
        CHECK_EQ(pre.g.run(pc), VAN_EXIT_SYSCALL);
        Want w;
        if (pc == kCode2) {  // none of kBlock runs; the exit is after the SVC
            w = arch(kCode, 1, 0, 0);
            w.pc = kCode2 + 8;
        } else {
            w = arch(kCode, 1, uint32_t((pc - kCode) / 4), kSvcIndex + 1, imm0);
        }
        w.x[11] = kCode;
        expect_both(ref, pre, w);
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
    both(kCode, 2);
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
        expect_both(ref, pre, arch(kCode, 5, 0));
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
        expect_both(ref, pre, arch(kCode, 1, 0));
    }
    auto v = profile(pre.g.e);
    CHECK_EQ(count(v, kBlock), 2);
    // An interrupt that arrives while the code runs is seen at the
    // transition after it returns.
    pre.set(5);
    ctx.stop_at = 4;
    ctx.cpu = pre.g.c;
    ctx.interrupt = true;
    CHECK_EQ(pre.g.run(kCode), VAN_EXIT_IRQ);
    CHECK(ctx.saw_pending);  // env->pending is the vCPU's pending word
    CHECK_EQ(pre.g.ex.pending, VAN_PENDING_KICK);
    van_cpu_clear(pre.g.c, VAN_PENDING_KICK);
    ctx.interrupt = false;
    expect_state(pre, arch(kCode, 5, 0, 4));
    CHECK_EQ(pre.g.ex.pc, kCode + 16);
    // A budget of one: the block at 4 runs (natively, up to the taken
    // branch) and the budget stops the run at its target.
    const int entered4 = ctx.entered[4];
    CHECK_EQ(pre.g.resume(1), VAN_EXIT_BUDGET);
    expect_state(pre, arch(kCode, 5, 0, 9));
    CHECK_EQ(pre.g.ex.pc, kCode + 36);
    CHECK_EQ(ctx.entered[4], entered4 + 1);
    CHECK_EQ(pre.g.resume(), VAN_EXIT_SYSCALL);
    ref.set(5);
    CHECK_EQ(ref.g.run(kCode), VAN_EXIT_SYSCALL);
    expect_both(ref, pre, arch(kCode, 5, 0));
}

// ---- the guest's live NZCV and FPSR at an entry --------------------------------------
//
// A gadget block sets NZCV (CMP) and FPSR (MSR) and branches to a block whose
// registered code reads every flag first. Once the branch is chained the
// whole run stays in one van_run dispatch, so the values exist only in the
// host NZCV and FPSR when pre_call is reached: st->pstate and st->fpsr still
// hold the values from before the run.
//
//   kCode:  cmp x8, x9 ; msr fpsr, x11 ; b kCode2
//   kCode2: 0 csel x0, x1, x2, eq ; 1 csel x3, x1, x2, mi ; 2 csel x4, x1, x2, vs
//           3 adc x5, x6, x7 ; 4 mrs x12, fpsr ; 5 msr fpsr, x13 ; 6 svc #0

namespace {

constexpr uint32_t csel(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t cond) {
    return 0x9A800000u | (rm << 16) | (cond << 12) | (rn << 5) | rd;
}
constexpr uint32_t adc(uint32_t rd, uint32_t rn, uint32_t rm) { return 0x9A000000u | (rm << 16) | (rn << 5) | rd; }

const std::vector<uint32_t> kFlagBlock = {csel(0, 1, 2, EQ), csel(3, 1, 2, MI), csel(4, 1, 2, VS),
                                          adc(5, 6, 7),      mrs(12, FPSR),     msr(FPSR, 13),
                                          svc(0)};

uint64_t host_fpsr() {
    uint64_t v;
    __asm__ volatile("mrs %0, fpsr" : "=r"(v));
    return v;
}
void set_host_fpsr(uint64_t v) { __asm__ volatile("msr fpsr, %0" ::"r"(v)); }

// The code of kFlagBlock: NZCV from st->pstate, FPSR in the host register.
van_precompiled_ret flag_entry(van_cpu_state* st, const van_precompiled_env*, void* ctx) {
    static_cast<PreCtx*>(ctx)->calls++;
    const uint64_t f = st->pstate >> 28;
    const bool n = f & 8, z = f & 4, c = f & 2, v = f & 1;
    st->x[0] = z ? st->x[1] : st->x[2];
    st->x[3] = n ? st->x[1] : st->x[2];
    st->x[4] = v ? st->x[1] : st->x[2];
    st->x[5] = st->x[6] + st->x[7] + (c ? 1 : 0);
    st->x[12] = host_fpsr();
    set_host_fpsr(st->x[13]);
    return {st->pc + 24, VAN_PRECOMPILED_FALLBACK};  // the SVC
}

const van_precompiled_fn kFlagEntries[7] = {flag_entry};

}  // namespace

TEST(precompiled_entry_sees_live_flags) {
    struct Case {
        uint64_t x8, x9, nzcv;  // CMP x8, x9 and the NZCV the architecture gives it
    };
    const Case cases[] = {
        {5, 5, 0x6},                                      // equal: Z, no borrow (C)
        {0, 1, 0x8},                                      // -1: N, a borrow
        {0x8000000000000000ull, 1, 0x3},                  // INT64_MIN - 1: C, signed overflow (V)
        {0x7fffffffffffffffull, ~uint64_t(0), 0x9},       // INT64_MAX - -1: N, a borrow, V
    };
    const uint64_t fpsr_in = 0x08000000;  // QC: st->fpsr before the run
    const uint64_t fpsr_set = 0x10;       // IXC: written by the gadget block's MSR
    const uint64_t fpsr_out = 0x01;       // IOC: written by the code's MSR
    for (const bool prof : {false, true}) {
        const van_engine_config cfg = profiling();
        Guest ref(prof ? &cfg : nullptr), pre(prof ? &cfg : nullptr);
        PreCtx ctx;
        van_precompiled_block blk{};
        blk.hash = van_code_hash(kFlagBlock.data(), kFlagBlock.size());
        blk.words = kFlagBlock.data();
        blk.nwords = uint32_t(kFlagBlock.size());
        blk.entries = kFlagEntries;
        blk.ctx = &ctx;
        CHECK(van_engine_register_precompiled(pre.e, &blk) != 0);
        const std::vector<uint32_t> head = {cmpr(8, 9), msr(FPSR, 11), b(int32_t((kCode2 - kCode - 8) / 4))};
        for (Guest* g : {&ref, &pre}) {
            g->load(kCode, head);
            g->load(kCode2, kFlagBlock);
        }
        for (const Case& k : cases) {
            for (int warm = 0; warm < 2; ++warm) {  // cold: through the dispatcher; warm: chained
                const uint64_t dispatches = pre.stats().dispatches;
                for (Guest* g : {&ref, &pre}) {
                    van_cpu_state_init(&g->st);
                    for (uint32_t r = 0; r < 31; ++r) g->st.x[r] = 0x2000 + 3 * r;
                    g->st.x[8] = k.x8;
                    g->st.x[9] = k.x9;
                    g->st.x[11] = fpsr_set;
                    g->st.x[13] = fpsr_out;
                    g->st.pstate = (~k.nzcv & 0xf) << 28;  // every flag the opposite of CMP's
                    g->st.fpsr = uint32_t(fpsr_in);
                    CHECK_EQ(g->run(kCode), VAN_EXIT_SYSCALL);
                    const bool n = k.nzcv & 8, z = k.nzcv & 4, c = k.nzcv & 2, v = k.nzcv & 1;
                    CHECK_EQ(g->st.x[0], z ? g->st.x[1] : g->st.x[2]);
                    CHECK_EQ(g->st.x[3], n ? g->st.x[1] : g->st.x[2]);
                    CHECK_EQ(g->st.x[4], v ? g->st.x[1] : g->st.x[2]);
                    CHECK_EQ(g->st.x[5], 0x2000 + 18 + 0x2000 + 21 + (c ? 1 : 0));
                    CHECK_EQ(g->st.x[12], fpsr_set);
                    CHECK_EQ(g->st.fpsr, fpsr_out);
                    CHECK_EQ(g->st.pstate, k.nzcv << 28);
                    CHECK_EQ(g->st.pc, kCode2 + 28);
                    CHECK_EQ(g->ex.pc, kCode2 + 28);
                }
                // Warm: one dispatch, so pre_call got the flags from gadget code.
                if (warm) CHECK_EQ(pre.stats().dispatches - dispatches, 1);
            }
        }
        CHECK_EQ(ctx.calls, 2 * int(std::size(cases)));
        CHECK(pre.stats().blocks_precompiled >= 1);
    }
}
