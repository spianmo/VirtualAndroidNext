// SPDX-License-Identifier: GPL-2.0-or-later
//
// System instructions: the CPU profile's registers, TPIDR, FPCR/FPSR, hints,
// barriers, and code invalidation (IC IVAU, host-side invalidation).
#include <cstring>

#include "check.h"
#include "guest.h"
#include "van/cpu_profile.h"

using namespace a64;
using testenv::Guest;

namespace {
constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kData = 0x10000000;

uint64_t host_cntfrq() {
    uint64_t v;
    __asm__ volatile("mrs %0, cntfrq_el0" : "=r"(v));
    return v;
}
uint64_t host_fpcr() {
    uint64_t v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    return v;
}
}  // namespace

TEST(profile_constants) {
    CHECK_EQ(VAN_PROFILE_HWCAP, 0x32BFFF);
    CHECK_EQ(VAN_PROFILE_HWCAP2, 0);
    CHECK_EQ((VAN_PROFILE_CTR_EL0 >> 28) & 3, 0);  // IDC = DIC = 0
    uint64_t v = 0;
    CHECK(van_profile_id_reg(0, 0, &v) && v == VAN_PROFILE_MIDR_EL1);
    CHECK(van_profile_id_reg(0, 5, &v) && v == VAN_PROFILE_MPIDR_EL1);
    CHECK(van_profile_id_reg(0, 6, &v) && v == 0);
    CHECK(!van_profile_id_reg(0, 1, &v));
    CHECK(!van_profile_id_reg(1, 0, &v));
    CHECK(van_profile_id_reg(6, 0, &v) && v == VAN_PROFILE_ID_AA64ISAR0_EL1);
    CHECK(van_profile_id_reg(3, 3, &v) && v == 0);
    CHECK(van_profile_id_reg(7, 7, &v) && v == 0);
    // CRC32 is advertised in both places.
    CHECK((VAN_PROFILE_HWCAP >> 7) & 1);
    CHECK_EQ((VAN_PROFILE_ID_AA64ISAR0_EL1 >> 16) & 0xf, 1);
}

TEST(mrs_profile_registers) {
    Guest g;
    g.load(kCode, {mrs(0, MIDR_EL1), mrs(1, sysreg(3, 0, 0, 0, 5)), mrs(2, sysreg(3, 0, 0, 6, 0)),
                   mrs(3, sysreg(3, 0, 0, 7, 0)), mrs(4, CTR_EL0), mrs(5, DCZID_EL0),
                   mrs(6, CNTFRQ_EL0), mrs(7, CNTVCT_EL0), mrs(8, sysreg(3, 3, 14, 0, 6)),
                   mrs(9, CNTVCT_EL0), mrs(10, sysreg(3, 0, 0, 4, 0)), mrs(11, sysreg(3, 0, 0, 2, 3)),
                   svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], VAN_PROFILE_MIDR_EL1);
    CHECK_EQ(g.st.x[1], VAN_PROFILE_MPIDR_EL1);
    CHECK_EQ(g.st.x[2], VAN_PROFILE_ID_AA64ISAR0_EL1);
    CHECK_EQ(g.st.x[3], VAN_PROFILE_ID_AA64MMFR0_EL1);
    CHECK_EQ(g.st.x[4], VAN_PROFILE_CTR_EL0);
    CHECK_EQ(g.st.x[5], VAN_PROFILE_DCZID_EL0);
    CHECK_EQ(g.st.x[6], host_cntfrq());
    CHECK(g.st.x[7] != 0);
    CHECK(g.st.x[8] >= g.st.x[7]);
    CHECK(g.st.x[9] >= g.st.x[8]);
    CHECK_EQ(g.st.x[10], VAN_PROFILE_ID_AA64PFR0_EL1);
    CHECK_EQ(g.st.x[11], 0);
}

TEST(mrs_msr_outside_the_el0_set_undefined) {
    Guest g;
    const uint32_t words[] = {
        mrs(0, sysreg(3, 0, 0, 1, 0)),     // ID space CRm 1: traps on Linux
        mrs(0, sysreg(3, 0, 0, 0, 1)),     // CRm 0, op2 1
        mrs(0, sysreg(3, 1, 0, 0, 0)),     // op1 1 (CCSIDR_EL1)
        mrs(0, sysreg(3, 3, 14, 0, 1)),    // CNTPCT_EL0
        mrs(0, sysreg(3, 3, 13, 0, 5)),    // TPIDR2_EL0 (SME)
        msr(TPIDRRO_EL0, 0),               // read-only at EL0
        msr(CTR_EL0, 0),
        0xd500409fu,                       // MSR PAN, #0 (immediate)
    };
    for (size_t i = 0; i < sizeof(words) / 4; ++i) {
        g.load(kCode + 0x10 * i, {words[i]});
        CHECK_EQ(g.run(kCode + 0x10 * i), VAN_EXIT_UNDEFINED);
        CHECK_EQ(g.ex.flags, 0);
    }
}

TEST(tpidr_registers) {
    Guest g;
    g.st.tpidr_el0 = 0x1111;
    g.st.tpidrro_el0 = 0x2222;
    g.load(kCode, {mrs(0, TPIDR_EL0), mrs(1, TPIDRRO_EL0), movz(2, 0x3333), msr(TPIDR_EL0, 2),
                   mrs(3, TPIDR_EL0), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 0x1111);
    CHECK_EQ(g.st.x[1], 0x2222);
    CHECK_EQ(g.st.x[3], 0x3333);
    CHECK_EQ(g.st.tpidr_el0, 0x3333);
}

TEST(fpcr_fpsr_masked_and_host_restored) {
    Guest g;
    const uint64_t before = host_fpcr();
    g.st.fpcr = 0x00400000;  // RMode = +inf
    g.load(kCode, {mrs(0, FPCR), movn(1, 0), msr(FPCR, 1), mrs(2, FPCR), msr(FPSR, 1),
                   mrs(3, FPSR), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 0x00400000);
    CHECK_EQ(g.st.x[2], VAN_PROFILE_FPCR_WRITABLE);
    CHECK_EQ(g.st.fpcr, VAN_PROFILE_FPCR_WRITABLE);
    CHECK_EQ(g.st.x[3], VAN_PROFILE_FPSR_WRITABLE);
    CHECK_EQ(g.st.fpsr, VAN_PROFILE_FPSR_WRITABLE);
    CHECK_EQ(host_fpcr(), before);
    // The FPSR shadow comes back on the next entry.
    g.load(kCode + 0x100, {mrs(4, FPSR), svc(0)});
    g.run(kCode + 0x100);
    CHECK_EQ(g.st.x[4], VAN_PROFILE_FPSR_WRITABLE);
}

TEST(hints_are_nops) {
    Guest g;
    // NOP YIELD WFE WFI SEV SEVL PACIASP AUTIASP PACIBSP AUTIBSP XPACLRI
    // PACIA1716 AUTIA1716 BTI c/j/jc CSDB, and an unallocated hint.
    const uint32_t hints[] = {0, 1, 2, 3, 4, 5, 25, 29, 27, 31, 7, 8, 12, 34, 36, 38, 20, 127};
    std::vector<uint32_t> c;
    li(c, 30, 0x0012345678abcdefull);
    li(c, 17, 0x00fedcba98765432ull);
    li(c, 16, 0x0055555555555555ull);
    for (uint32_t h : hints) c.push_back(hint(h));
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[30], 0x0012345678abcdefull);
    CHECK_EQ(g.st.x[17], 0x00fedcba98765432ull);
    CHECK_EQ(g.st.x[16], 0x0055555555555555ull);
}

TEST(barriers_and_cache_maintenance) {
    Guest g;
    g.map(kData);
    std::vector<uint32_t> c;
    li(c, 1, kData + 0x40);
    c.push_back(dmb_ish());
    c.push_back(0xd5033f9fu);   // dsb sy
    c.push_back(0xd503305fu);   // clrex
    c.push_back(0xd50b7b21u);   // dc cvau, x1
    c.push_back(0xd50b7e21u);   // dc civac, x1
    c.push_back(0xd50b7a21u);   // dc cvac, x1
    c.push_back(isb());
    c.push_back(movz(2, 1));
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[2], 1);
}

namespace {
uint64_t g_hook_va = 0;
int g_hook_calls = 0;
void hook(void*, uint64_t va, const void*) {
    g_hook_va = va;
    ++g_hook_calls;
}
}  // namespace

TEST(ic_ivau_invalidates_translations) {
    van_engine_config cfg{};
    cfg.code_invalidated = hook;
    Guest g(&cfg);
    // An RWX page with a function the guest rewrites:  f: movz x0, #1 ; ret
    g.map(kCode + 0x1000, VAN_PROT_READ | VAN_PROT_WRITE | VAN_PROT_EXEC);
    g.code(kCode + 0x1000, {movz(0, 1), ret()});
    std::vector<uint32_t> c;
    li(c, 5, kCode + 0x1000);
    c.push_back(blr(5));                 // x0 = 1
    c.push_back(mov(6, 0));
    li(c, 7, movz(0, 2));
    c.push_back(str_u(2, 7, 5, 0));      // rewrite to movz x0, #2
    c.push_back(blr(5));                 // stale translation: still 1
    c.push_back(mov(8, 0));
    c.push_back(0xd50b7b25u);            // dc cvau, x5
    c.push_back(dmb_ish());
    c.push_back(ic_ivau(5));
    c.push_back(isb());
    c.push_back(blr(5));                 // retranslated: 2
    c.push_back(svc(0));
    g.load(kCode, c);
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[6], 1);
    CHECK_EQ(g.st.x[8], 1);
    CHECK_EQ(g.st.x[0], 2);
    CHECK_EQ(g_hook_calls, 1);
    CHECK_EQ(g_hook_va, kCode + 0x1000);
    CHECK(g.stats().blocks_invalidated >= 1);
    // IC IVAU on an unmapped address faults like a read.
    g.load(kCode + 0x800, {movz(1, 0x10), ic_ivau(1), svc(0)});
    CHECK_EQ(g.run(kCode + 0x800), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.access, VAN_ACCESS_READ);
}

TEST(host_side_code_invalidation) {
    Guest g;
    g.load(kCode, {movz(0, 1), svc(0)});
    g.run(kCode);
    CHECK_EQ(g.st.x[0], 1);
    g.code(kCode, {movz(0, 2)});
    g.run(kCode);
    CHECK_EQ(g.st.x[0], 1);  // cached
    van_engine_invalidate_code(g.e, g.host(kCode), 4);
    g.run(kCode);
    CHECK_EQ(g.st.x[0], 2);
    g.code(kCode, {movz(0, 3)});
    van_aspace_invalidate(g.as, kCode, 4);
    g.run(kCode);
    CHECK_EQ(g.st.x[0], 3);
}

TEST(dc_by_va_faults_like_a_read) {
    // DC CVAC/CVAU/CIVAC maintain nothing but translate their address as a
    // read: a translation or permission fault reports CM and WnR in the ESR.
    const uint32_t ops[] = {0xd50b7a21u, 0xd50b7b21u, 0xd50b7e21u};  // dc cvac/cvau/civac, x1
    for (uint32_t op : ops) {
        Guest g;
        g.map(kData + 0x1000, VAN_PROT_WRITE);  // mapped, not readable
        g.map(kData);
        std::vector<uint32_t> c;
        li(c, 1, (0x5aull << 56) | (kData + 0x88));  // tagged, mapped
        c.push_back(op);
        c.push_back(movz(2, 1));
        li(c, 1, kData + 0x2040);                    // unmapped
        c.push_back(op);
        c.push_back(svc(0));
        g.load(kCode, c);
        CHECK_EQ(g.run(kCode), VAN_EXIT_PAGE_FAULT);
        CHECK_EQ(g.st.x[2], 1);
        CHECK_EQ(g.ex.pc, kCode + 4 * (c.size() - 2));
        CHECK_EQ(g.ex.fault_addr, kData + 0x2040);
        CHECK_EQ(g.ex.access, VAN_ACCESS_READ);
        CHECK_EQ(g.ex.fault, VAN_FAULT_TRANSLATION);
        CHECK_EQ(g.ex.esr >> 26, 0x24);
        CHECK_EQ(g.ex.esr & 0x3f, 0x07);
        CHECK_EQ((g.ex.esr >> 8) & 1, 1);  // CM
        CHECK_EQ((g.ex.esr >> 6) & 1, 1);  // WnR, as for every cache maintenance fault
        g.load(kCode + 0x800, {movz(1, 0x1000), movk(1, 0x1000, 1), op, svc(0)});
        CHECK_EQ(g.run(kCode + 0x800), VAN_EXIT_PAGE_FAULT);
        CHECK_EQ(g.ex.fault, VAN_FAULT_PERMISSION);
        CHECK_EQ(g.ex.fault_addr, kData + 0x1000);
        CHECK_EQ(g.ex.esr & 0x3f, 0x0f);
    }
}

TEST(ic_ivau_fault_syndrome) {
    Guest g;
    g.load(kCode, {movz(1, 0x10), ic_ivau(1), svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.pc, kCode + 4);
    CHECK_EQ(g.ex.fault_addr, 0x10);
    CHECK_EQ((g.ex.esr >> 8) & 1, 1);  // CM
    CHECK_EQ((g.ex.esr >> 6) & 1, 1);
}
