// SPDX-License-Identifier: GPL-2.0-or-later
//
// FP and Advanced SIMD: values from the architecture (IEEE 754 results, the
// AdvSIMDExpandImm and VFPExpandImm tables), FPCR modes and FPSR flags,
// FCCMP, structure loads and stores that cross a page (the bounce path) or
// fault, and the gadget families the translator picks. Native agreement over
// every encoding is engine-native-diff's job.
#include <cstring>
#include <string>

#include "check.h"
#include "guest.h"
#include "gadget_names.h"
#include "internal.h"

using namespace a64;
using testenv::Guest;

// Words assembled by the host assembler (base FP/SIMD ISA only).
extern "C" const uint32_t van_test_fp_words[];
#if defined(__APPLE__)
#define VAN_FP_SYM "_van_test_fp_words"
#else
#define VAN_FP_SYM "van_test_fp_words"
#endif
__asm__(".data\n"
        ".p2align 2\n"
        ".globl " VAN_FP_SYM "\n" VAN_FP_SYM ":\n"
        "  fadd d0, d1, d2\n"                                   // 0
        "  fdiv d3, d1, d2\n"                                   // 1
        "  fdiv d11, d1, d10\n"                                 // 2
        "  fdiv d12, d10, d10\n"                                // 3
        "  fadd d4, d5, d6\n"                                   // 4
        "  fadd d7, d8, d9\n"                                   // 5
        "  fcvt h9, s10\n"                                      // 6
        "  fcmp d1, d2\n"                                       // 7
        "  fccmp d1, d2, #4, eq\n"                              // 8
        "  fccmpe d3, d2, #0, al\n"                             // 9
        "  movi v11.4s, #0xab, lsl #8\n"                        // 10
        "  mvni v12.8h, #0x12\n"                                // 11
        "  orr v13.4s, #0x40, lsl #16\n"                        // 12
        "  bic v14.2s, #0x1\n"                                  // 13
        "  fmov v15.4s, #1.0\n"                                 // 14
        "  fmov d16, #-2.5\n"                                   // 15
        "  movi d17, #0xff00ff00ff00ff00\n"                     // 16
        "  movi v18.2d, #0xffffffffffffffff\n"                  // 17
        "  ld4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x1]\n"        // 18
        "  st4 {v0.16b, v1.16b, v2.16b, v3.16b}, [x2]\n"        // 19
        "  ld1 {v4.s}[3], [x1], #4\n"                           // 20
        "  umov w3, v1.b[5]\n"                                  // 21
        "  ins v2.d[1], x4\n"                                   // 22
        "  tbl v8.16b, {v30.16b, v31.16b}, v9.16b\n"            // 23
        "  ldr q5, [x1, #32]\n"                                 // 24
        "  fcsel s0, s1, s2, ne\n"                              // 25
        "  fmadd d20, d1, d2, d3\n"                             // 26
        "  fcvtzs x5, d6\n"                                     // 27
        "  scvtf s7, w8, #3\n"                                  // 28
        "  ldp q6, q7, [x1, #-32]!\n"                           // 29
        "  .text\n");

namespace {

constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kData = 0x10000000;
const uint32_t* const W = van_test_fp_words;

std::string gadget_name(const void* addr) {
    for (uint32_t i = 0; i < van::G_COUNT; ++i)
        if (van::kGadgetAddr[i] == addr) return van::kGadgetName[i];
    return "?";
}

std::string first_gadget(Guest& g, uint32_t insn) {
    g.load(kCode, {insn, svc(0)});
    van_exit ex{};
    van::Block* b = van::translate_block(g.e, g.as, nullptr, kCode, &ex);
    if (!b) return "";
    const std::string n = gadget_name(reinterpret_cast<const void*>(b->stream[0]));
    van::free_block(b);
    return n;
}

void setd(Guest& g, int v, uint64_t bits) {
    g.st.v[v][0] = bits;
    g.st.v[v][1] = 0;
}

constexpr uint32_t kIOC = 1u << 0, kDZC = 1u << 1, kOFC = 1u << 2, kIXC = 1u << 4, kIDC = 1u << 7,
                   kQC = 1u << 27;
constexpr uint32_t kFZ = 1u << 24, kDN = 1u << 25, kAHP = 1u << 26;

}  // namespace

TEST(fp_values_and_cumulative_flags) {
    Guest g;
    setd(g, 1, 0x3ff0000000000000ull);   // 1.0
    setd(g, 2, 0x4008000000000000ull);   // 3.0
    setd(g, 10, 0);                      // +0.0
    g.st.v[0][1] = 0x1234;               // a scalar write clears the upper half
    g.st.fpsr = kQC;
    g.load(kCode, {W[0], W[1], W[2], W[3], svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.v[0][0], 0x4010000000000000ull);  // 4.0
    CHECK_EQ(g.st.v[0][1], 0);
    CHECK_EQ(g.st.v[3][0], 0x3fd5555555555555ull);  // 1/3, round to nearest
    CHECK_EQ(g.st.v[11][0], 0x7ff0000000000000ull); // 1/0 = +inf
    CHECK_EQ(g.st.v[12][0], 0x7ff8000000000000ull); // 0/0 = default NaN
    CHECK_EQ(g.st.fpsr, kQC | kIOC | kDZC | kIXC);
}

TEST(fpcr_rounding_flush_default_nan_ahp) {
    Guest g;
    setd(g, 1, 0xbff0000000000000ull);   // -1.0
    setd(g, 2, 0x4008000000000000ull);   // 3.0
    g.load(kCode, {W[1], svc(0)});
    g.st.fpcr = 0x00400000;              // RMode +inf
    g.run(kCode);
    CHECK_EQ(g.st.v[3][0], 0xbfd5555555555555ull);
    g.st.fpcr = 0x00800000;              // RMode -inf
    g.run(kCode);
    CHECK_EQ(g.st.v[3][0], 0xbfd5555555555556ull);
    // A write to FPCR in the stream applies to the next instruction.
    g.st.fpcr = 0;
    g.load(kCode + 0x100, {movz(9, 0x80, 1), msr(FPCR, 9), W[1], svc(0)});
    g.run(kCode + 0x100);
    CHECK_EQ(g.st.v[3][0], 0xbfd5555555555556ull);
    CHECK_EQ(g.st.fpcr, 0x00800000);

    setd(g, 5, 1);                       // smallest subnormal
    setd(g, 6, 0);
    setd(g, 8, 0x7ff8000000000123ull);   // quiet NaN with a payload
    setd(g, 9, 0x3ff0000000000000ull);
    g.load(kCode + 0x200, {W[4], W[5], svc(0)});
    g.st.fpcr = 0;
    g.st.fpsr = 0;
    g.run(kCode + 0x200);
    CHECK_EQ(g.st.v[4][0], 1);
    CHECK_EQ(g.st.v[7][0], 0x7ff8000000000123ull);
    CHECK_EQ(g.st.fpsr, 0);
    g.st.fpcr = kFZ | kDN;
    g.run(kCode + 0x200);
    CHECK_EQ(g.st.v[4][0], 0);                       // input flushed to zero
    CHECK_EQ(g.st.v[7][0], 0x7ff8000000000000ull);   // default NaN
    CHECK_EQ(g.st.fpsr & kIDC, kIDC);

    g.st.v[10][0] = 0x47c35000;          // 100000.0f
    g.load(kCode + 0x300, {W[6], svc(0)});
    g.st.fpcr = 0;
    g.st.fpsr = 0;
    g.run(kCode + 0x300);
    CHECK_EQ(g.st.v[9][0], 0x7c00);                  // IEEE half: overflow to +inf
    CHECK_EQ(g.st.fpsr, kOFC | kIXC);
    g.st.fpcr = kAHP;
    g.st.fpsr = 0;
    g.run(kCode + 0x300);
    CHECK_EQ(g.st.v[9][0], 0x7e1a);                  // alternative half precision
    CHECK_EQ(g.st.fpsr, kIXC);
}

TEST(fccmp_selects_compare_or_immediate) {
    Guest g;
    setd(g, 1, 0x3ff0000000000000ull);   // 1.0
    setd(g, 2, 0x4000000000000000ull);   // 2.0
    setd(g, 3, 0x7ff8000000000000ull);   // NaN
    g.load(kCode, {W[7], W[8], mrs(0, NZCV),     // 1 < 2: not EQ, so NZCV = #4
                   cmpr(31, 31), W[8], mrs(1, NZCV),  // EQ: compare, N set
                   W[9], mrs(2, NZCV), svc(0)});      // FCCMPE with NaN, AL: unordered, IOC
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[0], 0x40000000u);
    CHECK_EQ(g.st.x[1], 0x80000000u);
    CHECK_EQ(g.st.x[2], 0x30000000u);
    CHECK_EQ(g.st.fpsr & kIOC, kIOC);
}

TEST(modified_immediates) {
    Guest g;
    for (int v = 11; v <= 18; ++v) g.st.v[v][0] = g.st.v[v][1] = 0x5555555555555555ull;
    g.load(kCode, {W[10], W[11], W[12], W[13], W[14], W[15], W[16], W[17], svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.v[11][0], 0x0000ab000000ab00ull);
    CHECK_EQ(g.st.v[11][1], 0x0000ab000000ab00ull);
    CHECK_EQ(g.st.v[12][0], 0xffedffedffedffedull);
    CHECK_EQ(g.st.v[12][1], 0xffedffedffedffedull);
    CHECK_EQ(g.st.v[13][0], 0x5555555555555555ull | 0x0040000000400000ull);
    CHECK_EQ(g.st.v[13][1], 0x5555555555555555ull | 0x0040000000400000ull);
    CHECK_EQ(g.st.v[14][0], 0x5555555455555554ull);  // .2S: low 64 bits, upper cleared
    CHECK_EQ(g.st.v[14][1], 0);
    CHECK_EQ(g.st.v[15][0], 0x3f8000003f800000ull);
    CHECK_EQ(g.st.v[15][1], 0x3f8000003f800000ull);
    CHECK_EQ(g.st.v[16][0], 0xc004000000000000ull);  // -2.5
    CHECK_EQ(g.st.v[16][1], 0);
    CHECK_EQ(g.st.v[17][0], 0xff00ff00ff00ff00ull);
    CHECK_EQ(g.st.v[17][1], 0);
    CHECK_EQ(g.st.v[18][0], ~0ull);
    CHECK_EQ(g.st.v[18][1], ~0ull);
}

TEST(structures_cross_pages_through_the_bounce_buffer) {
    Guest g;
    uint8_t* p0 = g.map(kData);
    uint8_t* p1 = g.map(kData + 0x1000);
    g.map(kData + 0x2000);
    g.map(kData + 0x3000);
    for (int i = 0; i < 0x1000; ++i) {
        p0[i] = uint8_t(i * 7 + 1);
        p1[i] = uint8_t(i * 5 + 3);
    }
    const uint64_t src = kData + 0x1000 - 20;   // crosses into page 1
    const uint64_t dst2 = kData + 0x3000 - 24;  // crosses into page 3
    g.st.x[1] = src;
    g.st.x[2] = dst2;
    const uint64_t slow0 = g.stats().slow_accesses;
    g.load(kCode, {W[18], W[19], svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK(g.stats().slow_accesses >= slow0 + 2);
    for (int r = 0; r < 4; ++r)
        for (int i = 0; i < 16; ++i) {
            const uint8_t want = *g.host(src + 4 * i + r);
            CHECK_EQ(reinterpret_cast<const uint8_t*>(g.st.v[r])[i], want);
        }
    for (int i = 0; i < 64; ++i) CHECK_EQ(*g.host(dst2 + i), *g.host(src + i));

    // Crossing into an unmapped page faults before anything moves.
    g.st.x[1] = kData + 0x4000 - 8;   // page 4 is unmapped
    uint64_t before[4][2];
    std::memcpy(before, g.st.v, sizeof before);
    g.load(kCode + 0x100, {W[18], svc(0)});
    CHECK_EQ(g.run(kCode + 0x100), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.pc, kCode + 0x100);
    CHECK_EQ(g.ex.fault_addr, kData + 0x4000);
    CHECK_EQ(g.ex.access, VAN_ACCESS_READ);
    CHECK(std::memcmp(before, g.st.v, sizeof before) == 0);
    g.st.x[2] = kData + 0x4000 - 8;
    uint8_t keep[8];
    std::memcpy(keep, g.host(kData + 0x4000 - 8), 8);
    g.load(kCode + 0x200, {W[19], svc(0)});
    CHECK_EQ(g.run(kCode + 0x200), VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(g.ex.access, VAN_ACCESS_WRITE);
    CHECK(std::memcmp(keep, g.host(kData + 0x4000 - 8), 8) == 0);

    // Lane load with post-index, through the TLB.
    g.st.x[1] = kData + 0x100;
    g.st.v[4][0] = g.st.v[4][1] = 0;
    g.load(kCode + 0x300, {W[20], svc(0)});
    CHECK_EQ(g.run(kCode + 0x300), VAN_EXIT_SYSCALL);
    uint32_t lane;
    std::memcpy(&lane, g.host(kData + 0x100), 4);
    CHECK_EQ(g.st.v[4][1] >> 32, lane);
    CHECK_EQ(g.st.v[4][0], 0);
    CHECK_EQ(g.st.x[1], kData + 0x104);
}

TEST(fp_general_register_moves_and_conversions) {
    Guest g;
    g.st.v[1][0] = 0x0706050403020100ull;
    g.st.x[4] = 0x1122334455667788ull;
    g.st.v[2][0] = 0xaaaa;
    setd(g, 6, 0xc05ec00000000000ull);   // -123.0
    g.st.x[8] = 20;                      // 20 / 2^3 = 2.5
    g.load(kCode, {W[21], W[22], W[27], W[28], svc(0)});
    CHECK_EQ(g.run(kCode), VAN_EXIT_SYSCALL);
    CHECK_EQ(g.st.x[3], 5);
    CHECK_EQ(g.st.v[2][0], 0xaaaa);
    CHECK_EQ(g.st.v[2][1], 0x1122334455667788ull);
    CHECK_EQ(g.st.x[5], uint64_t(-123));
    CHECK_EQ(g.st.v[7][0], 0x40200000);  // 2.5f
}

TEST(fp_families_picked_by_the_translator) {
    Guest g;
    CHECK(first_gadget(g, W[0]) == "fp_dnm");
    CHECK(first_gadget(g, W[7]) == "fp_cmp");
    CHECK(first_gadget(g, W[8]) == "fp_fccmp_eq");
    CHECK(first_gadget(g, W[9]) == "fp_cmp");          // FCCMPE ... AL is a compare
    CHECK(first_gadget(g, W[10]) == "fp_vset");
    CHECK(first_gadget(g, W[12]) == "fp_vorr128");
    CHECK(first_gadget(g, W[13]) == "fp_vbic64");
    CHECK(first_gadget(g, W[18]) == "vld4_none");
    CHECK(first_gadget(g, W[19]) == "vst4_none");
    CHECK(first_gadget(g, W[20]) == "vld1_imm");
    CHECK(first_gadget(g, W[21]) == "fp_xv");
    CHECK(first_gadget(g, W[22]) == "fp_vx");
    CHECK(first_gadget(g, W[23]) == "fp_tbl");
    CHECK(first_gadget(g, W[24]) == "ldrq_v_off");
    CHECK(first_gadget(g, W[26]) == "fp_dnma");
    CHECK(first_gadget(g, W[29]) == "ldpq_v_pre");
    // Every stub is the instruction with renamed registers, then RET.
    const auto* stubs = reinterpret_cast<const uint32_t*>(&van::van_fp_stubs);
    CHECK_EQ(stubs[1], 0xd65f03c0u);
    CHECK_EQ(stubs[2 * (van::kFpStubCount - 1) + 1], 0xd65f03c0u);
}
