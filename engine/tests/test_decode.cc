// SPDX-License-Identifier: GPL-2.0-or-later
//
// Decoder: table sanity, known encodings (assembled by the host assembler),
// DecodeBitMasks, and the test encoders in a64_asm.h.
#include <cstring>
#include <string>

#include "a64_asm.h"
#include "check.h"
#include "gadget_names.h"
#include "internal.h"

// Words assembled by the host assembler: an oracle independent of the
// decoder and of a64_asm.h.
extern "C" const uint32_t van_test_asm_words[];
#if defined(__APPLE__)
#define VAN_TEST_SYM "_van_test_asm_words"
#else
#define VAN_TEST_SYM "van_test_asm_words"
#endif
__asm__(".data\n"
        ".p2align 2\n"
        ".globl " VAN_TEST_SYM "\n" VAN_TEST_SYM ":\n"
        "  add x1, x1, #1\n"            // 0
        "  ret\n"                       // 1
        "  nop\n"                       // 2
        "  svc #0\n"                    // 3
        "  brk #1000\n"                 // 4
        "  mrs x0, tpidr_el0\n"         // 5
        "  ldr x0, [x1]\n"              // 6
        "  ldp x29, x30, [sp], #16\n"   // 7
        "  stp x29, x30, [sp, #-32]!\n" // 8
        "  cmp x3, #5\n"                // 9
        "  b.ne .+8\n"                  // 10
        "  movk x2, #0x1234, lsl #32\n" // 11
        "  adr x5, .+0x30\n"            // 12
        "  ubfx x1, x2, #4, #8\n"       // 13
        "  csinc w0, w1, w2, ge\n"      // 14
        "  ldrsw x7, [x8, x9, lsl #2]\n"// 15
        "  ldar w3, [x4]\n"             // 16
        "  dc zva, x6\n"                // 17
        "  ic ivau, x7\n"               // 18
        "  dmb ish\n"                   // 19
        "  hint #25\n"                  // 20 paciasp
        "  tbnz w3, #7, .+12\n"         // 21
        "  madd x0, x1, x2, x3\n"       // 22
        "  hlt #3\n"                    // 23
        "  extr x0, x1, x2, #13\n"      // 24
        "  ccmp x1, #4, #8, ne\n"       // 25
        "  ldur w2, [x3, #-7]\n"        // 26
        "  prfm pldl1keep, [x0]\n"      // 27
        "  .text\n");

namespace {

const van::FormDesc* dec(uint32_t w) { return van::decode(w); }
bool is(uint32_t w, const char* form) {
    const van::FormDesc* f = dec(w);
    return f && std::strcmp(f->name, form) == 0;
}

}  // namespace

TEST(decode_host_assembled) {
    const uint32_t* w = van_test_asm_words;
    const char* forms[] = {"ADD_imm", "RET", "HINT", "SVC", "BRK", "MRS_TPIDR_EL0", "LDR_x_uimm",
                           "LDP_x_post", "STP_x_pre", "SUBS_imm", "B_cond", "MOVK", "ADR", "UBFM",
                           "CSINC", "LDRSW_reg", "LDAR", "DC_ZVA", "IC_IVAU", "DMB", "HINT", "TBNZ",
                           "MADD", "HLT", "EXTR", "CCMP_imm", "LDUR_w", "PRFM_uimm"};
    for (size_t i = 0; i < sizeof(forms) / sizeof(forms[0]); ++i) {
        const van::FormDesc* f = dec(w[i]);
        CHECK(f != nullptr);
        if (f && std::strcmp(f->name, forms[i]) != 0) {
            std::fprintf(stderr, "word %zu (%08x) decodes as %s, expected %s\n", i, w[i], f->name, forms[i]);
            CHECK(false);
        }
    }
}

TEST(encoders_match_host_assembler) {
    using namespace a64;
    const uint32_t* w = van_test_asm_words;
    CHECK_EQ(addi(1, 1, 1), w[0]);
    CHECK_EQ(ret(), w[1]);
    CHECK_EQ(nop(), w[2]);
    CHECK_EQ(svc(0), w[3]);
    CHECK_EQ(brk(1000), w[4]);
    CHECK_EQ(mrs(0, TPIDR_EL0), w[5]);
    CHECK_EQ(ldr_u(3, 0, 1, 0), w[6]);
    CHECK_EQ(cmpi(3, 5), w[9]);
    CHECK_EQ(bcond(NE, 2), w[10]);
    CHECK_EQ(movk(2, 0x1234, 2), w[11]);
    CHECK_EQ(adr(5, 0x30), w[12]);
    CHECK_EQ(ldar(2, 3, 4), w[16]);
    CHECK_EQ(dc_zva(6), w[17]);
    CHECK_EQ(ic_ivau(7), w[18]);
    CHECK_EQ(dmb_ish(), w[19]);
    CHECK_EQ(hint(25), w[20]);
    CHECK_EQ(madd(0, 1, 2, 3), w[22]);
    CHECK_EQ(hlt(3), w[23]);
    CHECK_EQ(ldur(2, 2, 3, -7), w[26]);
}

TEST(decode_status_classes) {
    CHECK(is(0x00000000u, "UDF"));
    CHECK(is(0x1e622820u, "FADD_f"));             // fadd d0, d1, d2
    CHECK(is(0x3dc00020u, "LDR_v_uimm"));         // ldr q0, [x1]
    CHECK(is(0xc85f7c20u, "LDXR"));               // ldxr x0, [x1]
    CHECK(is(0xf8200041u, "LDADD"));              // ldadd x0, x1, [x2]
    CHECK(is(0x4e284800u, "AESE"));               // aese v0.16b, v0.16b
    CHECK(is(0xce608c00u, "RAX1"));               // rax1 v0.2d, v0.2d, v0.2d
    CHECK(is(0x1e7e0000u, "FJCVTZS"));            // fjcvtzs w0, d0
    CHECK(is(0xdac10020u, "PAC_dp1"));            // pacia x0, x1
    CHECK(is(0xd61f0800u | (1u << 5), "BR_pac")); // braaz x1
    CHECK(dec(0x04a00000u) == nullptr);           // SVE space: unallocated here
    CHECK(dec(0x1ac00000u | (0x0cu << 10)) == nullptr);  // 32-bit PACGA: unallocated
    // Features outside the profile decode as unallocated: FCMLA (FCMA),
    // FMLAL (FHM), BFCVTN (BF16), SMMLA (I8MM), FRINT32Z (FRINTTS), SM3SS1.
    for (uint32_t w : {0x6e80c400u, 0x0e20ec20u, 0x4ea16800u, 0x4e80a400u, 0x1e284000u, 0xce400000u})
        CHECK(dec(w) == nullptr);
    CHECK_EQ(uint32_t(dec(0x1e622820u)->status), uint32_t(van::FormStatus::Impl));
    CHECK_EQ(uint32_t(dec(0xdac10020u)->status), uint32_t(van::FormStatus::Undef));
    // No form is left unimplemented.
    for (const van::FormDesc& f : van::kForms) CHECK(f.status != van::FormStatus::Unimpl);
}

TEST(table_every_impl_form_reachable) {
    // Each implemented form decodes to itself for some fill of its free bits,
    // and the translator accepts some such encoding.
    uint64_t s = 88172645463325252ull;
    auto rnd = [&] {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return uint32_t(s >> 11);
    };
    static uint8_t page[VAN_GUEST_PAGE_SIZE];
    for (const van::FormDesc& f : van::kForms) {
        bool reached = false, accepted = f.status != van::FormStatus::Impl;
        for (int i = 0; i < 4000 && !(reached && accepted); ++i) {
            const uint32_t w = f.value | (rnd() & ~f.mask);
            if (dec(w) != &f) continue;
            reached = true;
            if (f.status == van::FormStatus::Impl) {
                van::Tx t;
                std::memcpy(page, &w, 4);
                t.page = page;
                t.max_insns = 1;
                t.slot_start.push_back(0);
                t.form = &f;
                accepted |= f.emit(t, w);
            }
        }
        if (!reached || !accepted) std::fprintf(stderr, "form %s: reached %d accepted %d\n", f.name, reached, accepted);
        CHECK(reached);
        CHECK(accepted);
    }
}

TEST(decode_bit_masks_known_values) {
    uint64_t w, t;
    CHECK(van::decode_bit_masks(1, 0, 0, true, 64, &w, &t));
    CHECK_EQ(w, 1);
    CHECK(van::decode_bit_masks(0, 0x3c, 0, true, 64, &w, &t));  // 2-bit elements, one bit
    CHECK_EQ(w, 0x5555555555555555ull);
    CHECK(van::decode_bit_masks(0, 0, 0, true, 64, &w, &t));     // 32-bit elements
    CHECK_EQ(w, 0x0000000100000001ull);
    CHECK(van::decode_bit_masks(1, 62, 1, true, 64, &w, &t));    // 63 ones rotated by 1
    CHECK_EQ(w, 0xbfffffffffffffffull);
    CHECK(van::decode_bit_masks(0, 0x07, 0x04, true, 32, &w, &t));  // 8 ones ror 4 (32-bit)
    CHECK_EQ(w, 0xf000000full);
    CHECK(!van::decode_bit_masks(1, 63, 0, true, 64, &w, &t));   // all ones: reserved
    CHECK(!van::decode_bit_masks(0, 0x3d, 0, true, 64, &w, &t)); // 2-bit all ones: reserved
    CHECK(!van::decode_bit_masks(0, 0x3e, 0, true, 64, &w, &t)); // len 0: reserved
    CHECK(van::decode_bit_masks(1, 63, 0, false, 64, &w, &t));   // bitfield: allowed
    CHECK_EQ(w, ~0ull);
    CHECK_EQ(t, ~0ull);
    CHECK(!van::decode_bit_masks(1, 0, 0, true, 32, &w, &t));    // 64-bit element, 32-bit op
}

TEST(gadget_names_unique_and_bound) {
    for (uint32_t i = 0; i < van::G_COUNT; ++i) {
        CHECK(van::kGadgetAddr[i] != nullptr);
        for (uint32_t j = i + 1; j < van::G_COUNT; ++j)
            if (van::kGadgetAddr[i] == van::kGadgetAddr[j]) {
                std::fprintf(stderr, "gadgets %s and %s share an address\n", van::kGadgetName[i],
                             van::kGadgetName[j]);
                CHECK(false);
            }
    }
}
