// SPDX-License-Identifier: GPL-2.0-or-later
//
// The encoder: every emitter's words decode (engine decoder) to the intended
// form with the intended fields, logical immediates round-trip through the
// architecture's DecodeBitMasks, constant sequences compute their value,
// labels resolve, and R(18) aborts.
#include <sys/wait.h>
#include <unistd.h>

#include <csignal>
#include <cstdio>
#include <cstring>
#include <vector>

#include "gen.h"
#include "check_util.h"
#include "internal.h"

using namespace van::cg;

namespace {

uint32_t field(uint32_t w, const char* name) {
    const van::FormDesc* f = van::decode(w);
    bool found = false;
    const uint32_t v = f ? van::form_field(f, w, name, &found) : 0;
    return found ? v : 0xffffffffu;
}

bool is(uint32_t w, van::FormId id) {
    const van::FormDesc* f = van::decode(w);
    return f && van::form_id(f) == id;
}

// Value a MOVZ/MOVN/MOVK/ORR-immediate/ADD/SUB sequence leaves in rd.
uint64_t interpret(const std::vector<uint32_t>& ws, uint32_t rd, uint64_t rn_value) {
    uint64_t regs[32] = {};
    regs[1] = rn_value;
    for (uint32_t w : ws) {
        const van::FormDesc* f = van::decode(w);
        const uint32_t d = w & 31, n = (w >> 5) & 31;
        switch (van::form_id(f)) {
        case van::F_MOVZ: regs[d] = uint64_t(bits(w, 20, 5)) << (16 * bits(w, 22, 21)); break;
        case van::F_MOVN: regs[d] = ~(uint64_t(bits(w, 20, 5)) << (16 * bits(w, 22, 21))); break;
        case van::F_MOVK: {
            const uint32_t sh = 16 * bits(w, 22, 21);
            regs[d] = (regs[d] & ~(0xffffull << sh)) | (uint64_t(bits(w, 20, 5)) << sh);
            break;
        }
        case van::F_ORR_imm: {
            uint64_t wm, tm;
            van::decode_bit_masks(bits(w, 22, 22), bits(w, 15, 10), bits(w, 21, 16), true, 64, &wm, &tm);
            regs[d] = (n == 31 ? 0 : regs[n]) | wm;
            break;
        }
        case van::F_ADD_imm: regs[d] = regs[n] + (uint64_t(bits(w, 21, 10)) << (12 * bits(w, 22, 22))); break;
        case van::F_SUB_imm: regs[d] = regs[n] - (uint64_t(bits(w, 21, 10)) << (12 * bits(w, 22, 22))); break;
        case van::F_ADD_reg: regs[d] = regs[n] + regs[(w >> 16) & 31]; break;
        default: return 0xdeadbeefdeadbeefull;
        }
    }
    return regs[rd];
}

}  // namespace

void run_encoder_tests() {
    // ---- forms and fields ----
    {
        Asm a;
        a.add_imm(true, R(1), R(2), 5);
        a.sub_imm(true, kBudget, kBudget, 7);
        a.add_imm(true, R(3), R(4), 1, true);
        a.add_reg(true, R(5), R(6), R(7), LSL, 4);
        a.sub_reg(true, kS30, kS16, kS30);
        a.add_ext(kS16, R(28), kS17, UXTW, 2);
        CHECK(a.and_imm(true, kS16, kS16, 0x00ffffffffffffffull));
        CHECK(a.eor_imm(true, kS30, kS30, 8));
        a.orr_reg(true, kS16, kS16, kBudget, LSR, 63);
        a.eor_reg(true, kS17, kS16, kS16, LSR, 14);
        a.bic_reg(true, kS17, kS17, kBudget);
        a.movz(false, kS17, 1023, 0);
        a.movk(true, R(9), 0xd400, 1);
        a.movn(true, R(9), 0, 0);
        a.ubfx(kS17, kS16, 12, 13);
        a.sbfx(kS16, R(5), 0, 56);
        a.bfxil(kS16, kS17, 0, 10);
        a.lsr(kS30, kS30, 12);
        a.ldr_u(3, R(8), kState, 0x40);
        a.str_u(2, kS16, kState, 0x404);
        a.ldp(true, kS30, kS17, kS17, 0);
        a.stp(true, kS16, kS17, kState, 0x130);
        a.ldr_r(3, R(0), kS16, kS17);
        a.ldrh_r(kS17, kS30, kS17, true);
        a.br(kS16);
        a.blr(kS30);
        a.ret(kS30);
        a.mrs(R(9), kSysNzcv);
        a.msr(kSysFpcr, kS16);
        a.isb();
        a.ldr_q(VReg{3}, kState, 0x230);
        a.str_q(VReg{3}, kState, 0x230);
        std::vector<uint32_t> w, r;
        CHECK(a.finish(&w, &r));
        size_t k = 1;
        CHECK(is(w[k], van::F_ADD_imm) && field(w[k], "rd") == 1 && field(w[k], "rn") == 2 && field(w[k], "imm12") == 5);
        ++k;
        CHECK(is(w[k], van::F_SUB_imm) && field(w[k], "rd") == 26 && field(w[k], "imm12") == 7);
        ++k;
        CHECK(is(w[k], van::F_ADD_imm) && field(w[k], "sh") == 1);
        ++k;
        CHECK(is(w[k], van::F_ADD_reg) && field(w[k], "rm") == 7 && field(w[k], "imm6") == 4);
        ++k;
        CHECK(is(w[k], van::F_SUB_reg) && field(w[k], "rd") == 30 && field(w[k], "rn") == 16);
        ++k;
        CHECK(is(w[k], van::F_ADD_ext) && field(w[k], "rn") == 28 && field(w[k], "option") == 2 && field(w[k], "imm3") == 2);
        ++k;
        CHECK(is(w[k], van::F_AND_imm) && field(w[k], "N") == 1 && field(w[k], "imms") == 55 && field(w[k], "immr") == 0);
        ++k;
        CHECK(is(w[k], van::F_EOR_imm));
        ++k;
        CHECK(is(w[k], van::F_ORR_reg) && field(w[k], "shift") == 1 && field(w[k], "imm6") == 63 && field(w[k], "rm") == 26);
        ++k;
        CHECK(is(w[k], van::F_EOR_reg) && field(w[k], "imm6") == 14);
        ++k;
        CHECK(is(w[k], van::F_BIC_reg) && field(w[k], "rd") == 17 && field(w[k], "rn") == 17 && field(w[k], "rm") == 26);
        ++k;
        CHECK(is(w[k], van::F_MOVZ) && field(w[k], "sf") == 0 && field(w[k], "imm16") == 1023);
        ++k;
        CHECK(is(w[k], van::F_MOVK) && field(w[k], "hw") == 1);
        ++k;
        CHECK(is(w[k], van::F_MOVN));
        ++k;
        CHECK(is(w[k], van::F_UBFM) && field(w[k], "immr") == 12 && field(w[k], "imms") == 24);
        ++k;
        CHECK(is(w[k], van::F_SBFM) && field(w[k], "imms") == 55);
        ++k;
        CHECK(is(w[k], van::F_BFM) && field(w[k], "immr") == 0 && field(w[k], "imms") == 9);
        ++k;
        CHECK(is(w[k], van::F_UBFM) && field(w[k], "immr") == 12 && field(w[k], "imms") == 63);
        ++k;
        CHECK(is(w[k], van::F_LDR_x_uimm) && field(w[k], "imm12") == 8 && field(w[k], "rn") == 20);
        ++k;
        CHECK(is(w[k], van::F_STR_w_uimm) && field(w[k], "imm12") == 0x101);
        ++k;
        CHECK(is(w[k], van::F_LDP_x_off) && field(w[k], "rt") == 30 && field(w[k], "rt2") == 17);
        ++k;
        CHECK(is(w[k], van::F_STP_x_off) && field(w[k], "imm7") == 0x26);
        ++k;
        CHECK(is(w[k], van::F_LDR_x_reg) && field(w[k], "rm") == 17 && field(w[k], "option") == 3 && field(w[k], "S") == 0);
        ++k;
        CHECK(is(w[k], van::F_LDRH_reg) && field(w[k], "S") == 1);
        ++k;
        CHECK(is(w[k], van::F_BR) && field(w[k], "rn") == 16);
        ++k;
        CHECK(is(w[k], van::F_BLR) && field(w[k], "rn") == 30);
        ++k;
        CHECK(is(w[k], van::F_RET) && field(w[k], "rn") == 30);
        ++k;
        CHECK(is(w[k], van::F_MRS_NZCV) && field(w[k], "rt") == 9);
        ++k;
        CHECK(is(w[k], van::F_MSR_FPCR) && field(w[k], "rt") == 16);
        ++k;
        CHECK(is(w[k], van::F_ISB));
        ++k;
        CHECK(is(w[k], van::F_LDR_v_uimm));
        ++k;
        CHECK(is(w[k], van::F_STR_v_uimm));
        CHECK(is(w[0], van::F_BRK));
    }
    // ---- branches and labels ----
    {
        Asm a;
        const Label top = a.label(), fwd = a.label(), far = a.label();
        a.bind(top);
        a.nop();
        a.b(fwd);
        a.bcond(NE, top);
        a.cbz(true, kS16, fwd);
        a.cbnz(false, kS17, top);
        a.tbz(kS16, 63, fwd);
        a.tbnz(kBudget, 5, top);
        a.adr(kS17, fwd);
        a.bl(far);
        a.bind(fwd);
        a.nop();
        a.cold();
        a.bind(far);
        a.ret(kS30);
        std::vector<uint32_t> w, r;
        CHECK(a.finish(&w, &r));
        // word offsets: header 0, top 1, b 2, b.ne 3, cbz 4, cbnz 5, tbz 6, tbnz 7, adr 8, bl 9, fwd 10, far 11 (cold 0)
        CHECK(is(w[2], van::F_B) && (w[2] & 0x3ffffff) == 8);
        CHECK(is(w[3], van::F_B_cond) && sext(bits(w[3], 23, 5), 19) == -2 && (w[3] & 15) == NE);
        CHECK(is(w[4], van::F_CBZ) && sext(bits(w[4], 23, 5), 19) == 6 && (w[4] >> 31) == 1);
        CHECK(is(w[5], van::F_CBNZ) && sext(bits(w[5], 23, 5), 19) == -4 && (w[5] >> 31) == 0);
        CHECK(is(w[6], van::F_TBZ) && sext(bits(w[6], 18, 5), 14) == 4 && field(w[6], "b5") == 1 && field(w[6], "b40") == 31);
        CHECK(is(w[7], van::F_TBNZ) && sext(bits(w[7], 18, 5), 14) == -6 && field(w[7], "b40") == 5);
        CHECK(is(w[8], van::F_ADR) && ((bits(w[8], 23, 5) << 2) | bits(w[8], 30, 29)) == 8);
        CHECK(is(w[9], van::F_BL) && (w[9] & 0x3ffffff) == 2);
        CHECK(a.offset_of(fwd) == 10 && a.offset_of(far) == 11);
        CHECK(a.hot_part() == 11 && r.size() == 1 && r[0] == 9);  // the BL into the cold part
        // a TBZ out of range is reported
        Asm b;
        const Label l = b.label();
        b.tbz(kS16, 0, l);
        for (int i = 0; i < 9000; ++i) b.nop();
        b.bind(l);
        b.nop();
        CHECK(!b.finish(&w, &r));
        // a target with nothing after it in its stream is refused
        Asm e;
        const Label end = e.label();
        e.b(end);
        e.bind(end);
        CHECK(!e.finish(&w, &r));
    }
    // ---- the two parts: a conditional branch or TBZ into the other part goes
    // to a veneer in its own part's island (one per target), B and BL across
    // are relocations; the rare stream starts the cold part ----
    {
        Asm a;
        const Label back = a.label(), stub = a.label(), body = a.label();
        a.bind(back);
        a.cbnz(true, kS16, stub);  // 1: to the hot island's veneer
        a.tbz(kS17, 3, stub);      // 2: the same veneer
        a.b(body);                 // 3: B into the cold part
        a.rare();
        a.bind(body);
        a.nop();                   // 5
        a.cbz(true, kS16, back);   // 6: to the cold island's veneer
        a.cold();
        a.bind(stub);
        a.b(back);                 // 7: B into the hot part
        std::vector<uint32_t> w, r;
        CHECK(a.finish(&w, &r));
        // header 0, cbnz 1, tbz 2, b 3, veneer 4 | nop 5, cbz 6 | b 7 | veneer 8
        CHECK(a.hot_part() == 5 && a.veneers() == 2 && w.size() == 9);
        CHECK(a.offset_of(back) == 1 && a.offset_of(body) == 5 && a.offset_of(stub) == 7);
        CHECK(is(w[1], van::F_CBNZ) && sext(bits(w[1], 23, 5), 19) == 3);
        CHECK(is(w[2], van::F_TBZ) && sext(bits(w[2], 18, 5), 14) == 2);
        CHECK(is(w[3], van::F_B) && sext(w[3] & 0x3ffffff, 26) == 2);
        CHECK(is(w[4], van::F_B) && sext(w[4] & 0x3ffffff, 26) == 3);
        CHECK(is(w[6], van::F_CBZ) && sext(bits(w[6], 23, 5), 19) == 2);
        CHECK(is(w[7], van::F_B) && sext(w[7] & 0x3ffffff, 26) == -6);
        CHECK(is(w[8], van::F_B) && sext(w[8] & 0x3ffffff, 26) == -7);
        CHECK(r == std::vector<uint32_t>({3, 4, 7, 8}));
        // an ADR of the other part is refused (nothing makes one)
        Asm b;
        const Label c = b.label();
        b.adr(kS17, c);
        b.cold();
        b.bind(c);
        b.nop();
        CHECK(!b.finish(&w, &r));
    }
    // ---- logical immediates: every valid encoding round-trips ----
    {
        int n = 0;
        for (uint32_t sf = 0; sf < 2; ++sf)
            for (uint32_t nb = 0; nb <= sf; ++nb)
                for (uint32_t immr = 0; immr < (sf ? 64u : 32u); ++immr)
                    for (uint32_t imms = 0; imms < 64; ++imms) {
                        uint64_t wm, tm;
                        if (!van::decode_bit_masks(nb, imms, immr, true, sf ? 64 : 32, &wm, &tm)) continue;
                        uint32_t nrs = 0;
                        CHECK(encode_bitmask(wm, sf, &nrs));
                        uint64_t wm2, tm2;
                        CHECK(van::decode_bit_masks(nrs >> 12, nrs & 63, (nrs >> 6) & 63, true, sf ? 64 : 32, &wm2, &tm2));
                        CHECK_EQ(wm2, wm);
                        ++n;
                    }
        CHECK(n > 5000);
        uint32_t nrs;
        CHECK(!encode_bitmask(0, true, &nrs) && !encode_bitmask(~0ull, true, &nrs) && !encode_bitmask(5, true, &nrs));
    }
    // ---- constants ----
    {
        uint64_t x = 0x9e3779b97f4a7c15ull;
        const uint64_t fixed[] = {0, 1, 0xffff, 0x10000, ~0ull, ~1ull, 0x00ffffffffffffffull, 0x8000000000000000ull,
                                  0x00fffffffffffffcull, 0x1234567890abcdefull, 0xffffffff00000000ull};
        for (int i = 0; i < 2000; ++i) {
            x ^= x << 13;
            x ^= x >> 7;
            x ^= x << 17;
            const uint64_t v = i < int(std::size(fixed)) ? fixed[i] : (i & 1 ? x : x & 0xffff0000ffffull);
            Asm a;
            a.mov_imm(R(5), v);
            std::vector<uint32_t> w, r;
            CHECK(a.finish(&w, &r));
            w.erase(w.begin());
            CHECK(w.size() <= 4);
            CHECK_EQ(interpret(w, 5, 0), v);
            const int64_t imm = int64_t(x >> (i % 50));
            Asm b;
            b.add_any(R(5), R(1), (i & 2) ? -imm : imm, R(6));
            CHECK(b.finish(&w, &r));
            w.erase(w.begin());
            CHECK_EQ(interpret(w, 5, 0x1000), 0x1000 + uint64_t((i & 2) ? -imm : imm));
        }
    }
    // ---- x18 is refused ----
    {
        const pid_t pid = fork();
        if (pid == 0) {
            std::freopen("/dev/null", "w", stderr);
            (void)R(18);
            _exit(0);
        }
        int status = 0;
        waitpid(pid, &status, 0);
        CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
    }
}
