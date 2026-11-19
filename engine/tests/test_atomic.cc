// SPDX-License-Identifier: GPL-2.0-or-later
//
// Exclusives and atomics: the monitor model (a store-exclusive is a host CAS
// against the value its load-exclusive observed, on the same address and
// size; exits and CLREX open the monitor), fault kinds (atomics and
// store-exclusives fault as writes), alignment, LSE values, LDAPUR/STLUR, and
// the fused compare-and-swap loop.
#include <cstring>
#include <string>

#include "check.h"
#include "guest.h"
#include "gadget_names.h"
#include "internal.h"

using namespace a64;
using testenv::Guest;

namespace {

constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kData = 0x10000000;

std::vector<std::string> block_gadgets(Guest& g, uint64_t pc) {
    van_exit ex{};
    van::Block* b = van::translate_block(g.e, g.as, nullptr, pc, &ex);
    std::vector<std::string> out;
    if (!b) return out;
    for (size_t i = 0; i < b->nwords; i += 2) {
        std::string n = "?";
        for (uint32_t k = 0; k < van::G_COUNT; ++k)
            if (van::kGadgetAddr[k] == reinterpret_cast<const void*>(b->stream[i])) n = van::kGadgetName[k];
        out.push_back(n);
    }
    van::free_block(b);
    return out;
}

bool has(const std::vector<std::string>& v, const char* name) {
    for (const auto& s : v)
        if (s == name) return true;
    return false;
}

}  // namespace

TEST(exclusive_store_succeeds_after_matching_load) {
    Guest g;
    g.map(kData);
    g.wr64(kData + 0x40, 41);
    g.st.x[1] = kData + 0x40;
    // ldaxr x2, [x1]; add x3, x2, #1; stlxr w4, x3, [x1]
    g.load(kCode, {ldxr(3, 2, 1, true), addi(3, 2, 1), stxr(3, 4, 3, 1, true), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 41);
    CHECK_EQ(g.st.x[4], 0);
    CHECK_EQ(g.rd64(kData + 0x40), 42);
    // Pairs: ldxp w5, w6, [x1]; stxp w7, w6, w5, [x1] swaps the halves.
    g.wr64(kData + 0x40, 0x2222222211111111ull);
    g.load(kCode + 0x100, {ldxp(false, 5, 6, 1), stxp(false, 7, 6, 5, 1), svc(0)});
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[7], 0);
    CHECK_EQ(g.rd64(kData + 0x40), 0x1111111122222222ull);
    // 2 x 64: ldaxp x5, x6, [x1]; stlxp w7, x6, x5, [x1]
    g.wr64(kData + 0x40, 1);
    g.wr64(kData + 0x48, 2);
    g.load(kCode + 0x200, {ldxp(true, 5, 6, 1, true), stxp(true, 7, 6, 5, 1, true), svc(0)});
    CHECK_EQ(g.run(kCode + 0x200), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[7], 0);
    CHECK_EQ(g.rd64(kData + 0x40), 2);
    CHECK_EQ(g.rd64(kData + 0x48), 1);
}

TEST(exclusive_store_fails_without_a_matching_reservation) {
    Guest g;
    g.map(kData);
    g.map(kData + 0x1000);
    g.st.x[1] = kData + 0x40;
    g.st.x[8] = kData + 0x1040;
    g.st.x[3] = 0x77;
    const uint32_t fail_cases[][3] = {
        {stxr(3, 4, 3, 1), nop(), nop()},                 // no reservation
        {ldxr(3, 2, 1), clrex(), stxr(3, 4, 3, 1)},       // CLREX opened the monitor
        {ldxr(3, 2, 8), stxr(3, 4, 3, 1), nop()},         // reservation elsewhere
        {ldxr(2, 2, 1), stxr(3, 4, 3, 1), nop()},         // other size
        {ldxr(3, 2, 1), svc(1), stxr(3, 4, 3, 1)},        // an exit cleared it
    };
    for (size_t i = 0; i < sizeof(fail_cases) / sizeof(fail_cases[0]); ++i) {
        g.wr64(kData + 0x40, 5);
        g.st.x[4] = 0;
        const uint64_t pc = kCode + 0x100 * i;
        g.load(pc, {fail_cases[i][0], fail_cases[i][1], fail_cases[i][2], svc(0)});
        uint32_t k = g.run(pc);
        if (k == VAN_EXIT_SYSCALL && g.ex.imm == 1) k = g.resume();
        CHECK_EQ(k, VAN_EXIT_SYSCALL);
        CHECK_EQ(g.st.x[4], 1);
        CHECK_EQ(g.rd64(kData + 0x40), 5);
    }
    // The ABA case the CAS model accepts: the value is back, so the store succeeds.
    g.load(kCode + 0x800, {ldxr(3, 2, 1), movz(9, 6), str_u(3, 9, 1, 0), movz(9, 5), str_u(3, 9, 1, 0),
                           stxr(3, 4, 3, 1), svc(0)});
    CHECK_EQ(g.run(kCode + 0x800), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[4], 0);
    CHECK_EQ(g.rd64(kData + 0x40), 0x77);
}

TEST(atomics_and_store_exclusive_fault_as_writes) {
    Guest g;
    g.map(kData, VAN_PROT_READ);
    g.wr64(kData + 0x10, 9);
    g.st.x[1] = kData + 0x10;
    // LDXR on a read-only page succeeds; the STXR then takes a write fault.
    g.load(kCode, {ldxr(3, 2, 1), stxr(3, 4, 2, 1), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.pc, kCode + 4);
    CHECK_EQ(g.st.x[2], 9);
    CHECK_EQ(g.ex.access, VAN_ACCESS_WRITE);
    CHECK_EQ(g.ex.fault, VAN_FAULT_PERMISSION);
    CHECK_EQ((g.ex.esr >> 6) & 1, 1);  // WnR
    const uint32_t rmw[] = {lse(0, 3, 2, 3, 1), lse(8, 2, 2, 3, 1, true, true), cas(3, 2, 3, 1),
                            casp(true, 2, 4, 1)};
    for (size_t i = 0; i < sizeof(rmw) / 4; ++i) {
        g.load(kCode + 0x100 * (i + 1), {rmw[i], svc(0)});
        CHECK_EQ(g.run(kCode + 0x100 * (i + 1)), VAN_EXIT_PAGE_FAULT);
        CHECK_EQ(g.ex.access, VAN_ACCESS_WRITE);
        CHECK_EQ(g.ex.fault, VAN_FAULT_PERMISSION);
    }
    // Unmapped: a translation fault, read for LDXR.
    g.st.x[1] = kData + 0x5000;
    g.load(kCode + 0x800, {ldxr(2, 2, 1), svc(0)});
    CHECK_EQ(g.run(kCode + 0x800), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.access, VAN_ACCESS_READ);
    CHECK_EQ(g.ex.fault, VAN_FAULT_TRANSLATION);
}

TEST(atomic_alignment_and_undefined_pairs) {
    Guest g;
    g.map(kData);
    const uint32_t mis[] = {lse(0, 3, 2, 3, 1), ldxr(2, 2, 1), stxr(1, 4, 2, 1), cas(2, 2, 3, 1),
                            ldxp(true, 2, 3, 1), casp(false, 2, 4, 1)};
    for (size_t i = 0; i < sizeof(mis) / 4; ++i) {
        g.st.x[1] = kData + 0x41;  // misaligned for every size above a byte
        g.load(kCode + 0x100 * i, {mis[i], svc(0)});
        CHECK_EQ(g.run(kCode + 0x100 * i), VAN_EXIT_ALIGNMENT);
        CHECK_EQ(g.ex.pc, kCode + 0x100 * i);
        CHECK_EQ(g.ex.esr & 0x3f, 0x21);
        CHECK_EQ(g.ex.fault_addr, kData + 0x41);
    }
    // LDXP 2 x 64 needs 16-byte alignment; CASP needs even register pairs.
    g.st.x[1] = kData + 0x48;
    g.load(kCode + 0x800, {ldxp(true, 2, 3, 1), svc(0)});
    CHECK_EQ(g.run(kCode + 0x800), VAN_EXIT_ALIGNMENT);
    g.load(kCode + 0x900, {casp(true, 3, 4, 1), svc(0)});
    CHECK_EQ(g.run(kCode + 0x900), VAN_EXIT_UNDEFINED);
    CHECK_EQ(g.ex.flags, 0);
}

TEST(lse_values) {
    Guest g;
    g.map(kData);
    g.st.x[1] = kData;
    const struct {
        uint32_t op;
        uint64_t mem, arg, want_mem;
    } cases[] = {
        {0, 5, 3, 8}, {1, 0xff, 0x0f, 0xf0}, {2, 0xff, 0x0f, 0xf0}, {3, 0xf0, 0x0f, 0xff},
        {4, uint64_t(-5), 3, 3}, {5, uint64_t(-5), 3, uint64_t(-5)}, {6, uint64_t(-5), 3, uint64_t(-5)},
        {7, uint64_t(-5), 3, 3}, {8, 1, 2, 2},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        g.wr64(kData, cases[i].mem);
        g.st.x[2] = cases[i].arg;
        g.load(kCode + 0x100 * i, {lse(cases[i].op, 3, 2, 3, 1, true, true), svc(0)});
        CHECK_EQ(g.run(kCode + 0x100 * i), VAN_EXIT_SYSCALL);
        CHECK_EQ(g.st.x[3], cases[i].mem);
        CHECK_EQ(g.rd64(kData), cases[i].want_mem);
    }
    // ST<op> (Rt = XZR), byte size; CAS returns the old value; CASP on pairs.
    g.wr64(kData, 0x1ff);
    g.st.x[2] = 1;
    g.load(kCode + 0x1000, {lse(0, 0, 2, 31, 1), svc(0)});
    g.run(kCode + 0x1000);
    CHECK_EQ(g.rd64(kData), 0x100);
    g.st.x[4] = 0x100;
    g.st.x[5] = 0xabc;
    g.load(kCode + 0x1100, {cas(3, 4, 5, 1, true, true), svc(0)});
    g.run(kCode + 0x1100);
    CHECK_EQ(g.st.x[4], 0x100);
    CHECK_EQ(g.rd64(kData), 0xabc);
    g.wr64(kData + 0x10, 7);
    g.wr64(kData + 0x18, 8);
    g.st.x[1] = kData + 0x10;
    g.st.x[6] = 7, g.st.x[7] = 8, g.st.x[8] = 70, g.st.x[9] = 80;
    g.load(kCode + 0x1200, {casp(true, 6, 8, 1), svc(0)});
    g.run(kCode + 0x1200);
    CHECK_EQ(g.rd64(kData + 0x10), 70);
    CHECK_EQ(g.rd64(kData + 0x18), 80);
}

TEST(ldapur_stlur_offsets_and_alignment) {
    Guest g;
    g.map(kData);
    g.st.x[1] = kData + 0x100;
    g.st.x[2] = 0x80;
    // stlurb w2, [x1, #-1]; ldapursb x3, [x1, #-1]; ldapursb w4, [x1, #-1]; ldapur x5, [x1, #-8]
    const uint32_t stlurb = 0x19000000u | (0x1ffu << 12) | (1 << 5) | 2;
    const uint32_t ldapursb_x = 0x19800000u | (0x1ffu << 12) | (1 << 5) | 3;
    const uint32_t ldapursb_w = 0x19c00000u | (0x1ffu << 12) | (1 << 5) | 4;
    const uint32_t ldapur_x = 0xd9400000u | (0x1f8u << 12) | (1 << 5) | 5;
    g.load(kCode, {stlurb, ldapursb_x, ldapursb_w, ldapur_x, svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[3], 0xffffffffffffff80ull);
    CHECK_EQ(g.st.x[4], 0xffffff80ull);
    CHECK_EQ(g.st.x[5], g.rd64(kData + 0xf8));
    const uint32_t ldapur_w_mis = 0x99400000u | (0x1u << 12) | (1 << 5) | 5;  // [x1, #1]
    g.load(kCode + 0x100, {ldapur_w_mis, svc(0)});
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_ALIGNMENT);
}

TEST(casloop_fusion) {
    // L: ldaxr x2, [x1]; cmp x2, x3; b.ne F; stlxr w2, x4, [x1]; cbnz w2, L; F: svc
    Guest g;
    g.map(kData);
    g.st.x[1] = kData + 0x80;
    const std::vector<uint32_t> loop = {ldxr(3, 2, 1, true), cmpr(2, 3), bcond(NE, 3),
                                        stxr(3, 2, 4, 1, true), cbnz(2, -4, false), svc(0)};
    g.load(kCode, loop);
    const auto gs = block_gadgets(g, kCode);
    CHECK(!gs.empty() && gs[0] == "casloop_al_x");
    CHECK(has(gs, "ldaxr_x"));
    CHECK(has(gs, "stlxr_x"));
    // Success, first with a cold TLB (unfused entries), then warm (fused head).
    for (int round = 0; round < 2; ++round) {
        g.wr64(kData + 0x80, 10);
        g.st.x[3] = 10;
        g.st.x[4] = 20;
        g.st.pstate = 0;
        CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
        CHECK_EQ(g.rd64(kData + 0x80), 20);
        CHECK_EQ(g.st.x[2], 0);                      // status overwrote the loaded value
        CHECK_EQ(g.st.pstate >> 28, 0x6);            // Z and C from cmp 10, 10
    }
    // Failure: memory unchanged, branch taken with the loaded value and the
    // reservation of the load-exclusive still open.
    g.wr64(kData + 0x80, 11);
    g.st.x[3] = 10;
    g.load(kCode + 0x100, {ldxr(3, 2, 1, true), cmpr(2, 3), bcond(NE, 3), stxr(3, 2, 4, 1, true),
                           cbnz(2, -4, false), movz(9, 99), stxr(3, 5, 9, 1), svc(0)});
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 11);
    CHECK_EQ(g.st.pstate >> 28, 0x2);                // C from cmp 11, 10
    CHECK_EQ(g.st.x[5], 0);                          // the open reservation lets this one store
    CHECK_EQ(g.rd64(kData + 0x80), 99);
    // A misaligned address takes the unfused path and faults at the LDAXR.
    g.st.x[1] = kData + 0x84;
    CHECK_EQ(g.run(kCode), VAN_EXIT_ALIGNMENT);
    CHECK_EQ(g.ex.pc, kCode);
}
