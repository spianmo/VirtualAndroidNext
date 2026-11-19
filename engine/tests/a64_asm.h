// SPDX-License-Identifier: GPL-2.0-or-later
//
// Minimal A64 encoder for the engine's tests. Encodings follow the Arm
// architecture's instruction formats; a few are cross-checked against the
// host assembler in test_decode.cc.
#pragma once

#include <cstdint>
#include <vector>

namespace a64 {

constexpr uint32_t ZR = 31, SP = 31;

inline uint32_t movz(uint32_t rd, uint32_t imm16, uint32_t hw = 0, bool x = true) {
    return (x ? 0xD2800000u : 0x52800000u) | (hw << 21) | ((imm16 & 0xffff) << 5) | rd;
}
inline uint32_t movk(uint32_t rd, uint32_t imm16, uint32_t hw = 0, bool x = true) {
    return (x ? 0xF2800000u : 0x72800000u) | (hw << 21) | ((imm16 & 0xffff) << 5) | rd;
}
inline uint32_t movn(uint32_t rd, uint32_t imm16, uint32_t hw = 0, bool x = true) {
    return (x ? 0x92800000u : 0x12800000u) | (hw << 21) | ((imm16 & 0xffff) << 5) | rd;
}
// add/sub (immediate), 12-bit unsigned immediate, optional lsl #12
inline uint32_t addi(uint32_t rd, uint32_t rn, uint32_t imm, bool x = true, bool sh = false) {
    return (x ? 0x91000000u : 0x11000000u) | (uint32_t(sh) << 22) | ((imm & 0xfff) << 10) | (rn << 5) | rd;
}
inline uint32_t addsi(uint32_t rd, uint32_t rn, uint32_t imm, bool x = true) {
    return (x ? 0xB1000000u : 0x31000000u) | ((imm & 0xfff) << 10) | (rn << 5) | rd;
}
inline uint32_t subi(uint32_t rd, uint32_t rn, uint32_t imm, bool x = true) {
    return (x ? 0xD1000000u : 0x51000000u) | ((imm & 0xfff) << 10) | (rn << 5) | rd;
}
inline uint32_t subsi(uint32_t rd, uint32_t rn, uint32_t imm, bool x = true) {
    return (x ? 0xF1000000u : 0x71000000u) | ((imm & 0xfff) << 10) | (rn << 5) | rd;
}
inline uint32_t cmpi(uint32_t rn, uint32_t imm, bool x = true) { return subsi(ZR, rn, imm, x); }
// add/sub (shifted register)
inline uint32_t addr(uint32_t rd, uint32_t rn, uint32_t rm, bool x = true) {
    return (x ? 0x8B000000u : 0x0B000000u) | (rm << 16) | (rn << 5) | rd;
}
inline uint32_t subr(uint32_t rd, uint32_t rn, uint32_t rm, bool x = true) {
    return (x ? 0xCB000000u : 0x4B000000u) | (rm << 16) | (rn << 5) | rd;
}
inline uint32_t subsr(uint32_t rd, uint32_t rn, uint32_t rm, bool x = true) {
    return (x ? 0xEB000000u : 0x6B000000u) | (rm << 16) | (rn << 5) | rd;
}
inline uint32_t cmpr(uint32_t rn, uint32_t rm, bool x = true) { return subsr(ZR, rn, rm, x); }
inline uint32_t orrr(uint32_t rd, uint32_t rn, uint32_t rm, bool x = true) {
    return (x ? 0xAA000000u : 0x2A000000u) | (rm << 16) | (rn << 5) | rd;
}
inline uint32_t mov(uint32_t rd, uint32_t rm, bool x = true) { return orrr(rd, ZR, rm, x); }
inline uint32_t madd(uint32_t rd, uint32_t rn, uint32_t rm, uint32_t ra, bool x = true) {
    return (x ? 0x9B000000u : 0x1B000000u) | (rm << 16) | (ra << 10) | (rn << 5) | rd;
}
// loads and stores (unsigned scaled offset); size 0..3
inline uint32_t ldr_u(uint32_t size, uint32_t rt, uint32_t rn, uint32_t off_bytes) {
    return 0x39400000u | (size << 30) | (((off_bytes >> size) & 0xfff) << 10) | (rn << 5) | rt;
}
inline uint32_t str_u(uint32_t size, uint32_t rt, uint32_t rn, uint32_t off_bytes) {
    return 0x39000000u | (size << 30) | (((off_bytes >> size) & 0xfff) << 10) | (rn << 5) | rt;
}
inline uint32_t ldur(uint32_t size, uint32_t rt, uint32_t rn, int32_t off) {
    return 0x38400000u | (size << 30) | ((uint32_t(off) & 0x1ff) << 12) | (rn << 5) | rt;
}
inline uint32_t stur(uint32_t size, uint32_t rt, uint32_t rn, int32_t off) {
    return 0x38000000u | (size << 30) | ((uint32_t(off) & 0x1ff) << 12) | (rn << 5) | rt;
}
inline uint32_t ldp_x(uint32_t rt, uint32_t rt2, uint32_t rn, int32_t off) {
    return 0xA9400000u | ((uint32_t(off / 8) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt;
}
inline uint32_t stp_x(uint32_t rt, uint32_t rt2, uint32_t rn, int32_t off) {
    return 0xA9000000u | ((uint32_t(off / 8) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt;
}
inline uint32_t ldar(uint32_t size, uint32_t rt, uint32_t rn) {
    return 0x08DFFC00u | (size << 30) | (rn << 5) | rt;
}
// branches (offsets in instructions)
inline uint32_t b(int32_t off) { return 0x14000000u | (uint32_t(off) & 0x3ffffff); }
inline uint32_t bl(int32_t off) { return 0x94000000u | (uint32_t(off) & 0x3ffffff); }
inline uint32_t bcond(uint32_t cond, int32_t off) {
    return 0x54000000u | ((uint32_t(off) & 0x7ffff) << 5) | cond;
}
inline uint32_t cbz(uint32_t rt, int32_t off, bool x = true) {
    return (x ? 0xB4000000u : 0x34000000u) | ((uint32_t(off) & 0x7ffff) << 5) | rt;
}
inline uint32_t cbnz(uint32_t rt, int32_t off, bool x = true) {
    return (x ? 0xB5000000u : 0x35000000u) | ((uint32_t(off) & 0x7ffff) << 5) | rt;
}
inline uint32_t br(uint32_t rn) { return 0xD61F0000u | (rn << 5); }
inline uint32_t blr(uint32_t rn) { return 0xD63F0000u | (rn << 5); }
inline uint32_t ret(uint32_t rn = 30) { return 0xD65F0000u | (rn << 5); }
inline uint32_t adr(uint32_t rd, int32_t off_bytes) {
    const uint32_t imm = uint32_t(off_bytes) & 0x1fffff;
    return 0x10000000u | ((imm & 3) << 29) | ((imm >> 2) << 5) | rd;
}
inline uint32_t adrp(uint32_t rd, int32_t pages) {
    const uint32_t imm = uint32_t(pages) & 0x1fffff;
    return 0x90000000u | ((imm & 3) << 29) | ((imm >> 2) << 5) | rd;
}
// exceptions and system
inline uint32_t svc(uint32_t imm) { return 0xD4000001u | (imm << 5); }
inline uint32_t brk(uint32_t imm) { return 0xD4200000u | (imm << 5); }
inline uint32_t hlt(uint32_t imm) { return 0xD4400000u | (imm << 5); }
inline uint32_t udf(uint32_t imm) { return imm & 0xffff; }
inline uint32_t nop() { return 0xD503201Fu; }
inline uint32_t hint(uint32_t n) { return 0xD503201Fu | (n << 5); }
inline uint32_t isb() { return 0xD5033FDFu; }
inline uint32_t mrs(uint32_t rt, uint32_t sysreg) { return 0xD5300000u | (sysreg << 5) | rt; }
inline uint32_t msr(uint32_t sysreg, uint32_t rt) { return 0xD5100000u | (sysreg << 5) | rt; }
// sysreg = o0:op1:CRn:CRm:op2 with op0 = 2 + o0
constexpr uint32_t sysreg(uint32_t op0, uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) {
    return ((op0 - 2) << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
}
constexpr uint32_t TPIDR_EL0 = sysreg(3, 3, 13, 0, 2);
constexpr uint32_t TPIDRRO_EL0 = sysreg(3, 3, 13, 0, 3);
constexpr uint32_t NZCV = sysreg(3, 3, 4, 2, 0);
constexpr uint32_t FPCR = sysreg(3, 3, 4, 4, 0);
constexpr uint32_t FPSR = sysreg(3, 3, 4, 4, 1);
constexpr uint32_t CNTVCT_EL0 = sysreg(3, 3, 14, 0, 2);
constexpr uint32_t CNTFRQ_EL0 = sysreg(3, 3, 14, 0, 0);
constexpr uint32_t CTR_EL0 = sysreg(3, 3, 0, 0, 1);
constexpr uint32_t DCZID_EL0 = sysreg(3, 3, 0, 0, 7);
constexpr uint32_t MIDR_EL1 = sysreg(3, 0, 0, 0, 0);
inline uint32_t dc_zva(uint32_t rt) { return 0xD50B7420u | rt; }
inline uint32_t ic_ivau(uint32_t rt) { return 0xD50B7520u | rt; }
inline uint32_t dmb_ish() { return 0xD5033BBFu; }

// exclusives and atomics (size 0..3 = B H W X)
inline uint32_t ldxr(uint32_t size, uint32_t rt, uint32_t rn, bool acq = false) {
    return 0x085F7C00u | (size << 30) | (uint32_t(acq) << 15) | (rn << 5) | rt;
}
inline uint32_t stxr(uint32_t size, uint32_t rs, uint32_t rt, uint32_t rn, bool rel = false) {
    return 0x08007C00u | (size << 30) | (rs << 16) | (uint32_t(rel) << 15) | (rn << 5) | rt;
}
inline uint32_t ldxp(bool x, uint32_t rt, uint32_t rt2, uint32_t rn, bool acq = false) {
    return 0x887F0000u | (uint32_t(x) << 30) | (uint32_t(acq) << 15) | (rt2 << 10) | (rn << 5) | rt;
}
inline uint32_t stxp(bool x, uint32_t rs, uint32_t rt, uint32_t rt2, uint32_t rn, bool rel = false) {
    return 0x88200000u | (uint32_t(x) << 30) | (rs << 16) | (uint32_t(rel) << 15) | (rt2 << 10) |
           (rn << 5) | rt;
}
inline uint32_t cas(uint32_t size, uint32_t rs, uint32_t rt, uint32_t rn, bool acq = false,
                    bool rel = false) {
    return 0x08A07C00u | (size << 30) | (uint32_t(acq) << 22) | (rs << 16) | (uint32_t(rel) << 15) |
           (rn << 5) | rt;
}
inline uint32_t casp(bool x, uint32_t rs, uint32_t rt, uint32_t rn, bool acq = false, bool rel = false) {
    return 0x08207C00u | (uint32_t(x) << 30) | (uint32_t(acq) << 22) | (rs << 16) |
           (uint32_t(rel) << 15) | (rn << 5) | rt;
}
// LD<op> (op 0..7: add clr eor set smax smin umax umin), op 8 = SWP
inline uint32_t lse(uint32_t op, uint32_t size, uint32_t rs, uint32_t rt, uint32_t rn, bool a = false,
                    bool r = false) {
    const uint32_t o3 = op == 8, opc = op == 8 ? 0 : op;
    return 0x38200000u | (size << 30) | (uint32_t(a) << 23) | (uint32_t(r) << 22) | (rs << 16) |
           (o3 << 15) | (opc << 12) | (rn << 5) | rt;
}
inline uint32_t clrex() { return 0xD503305Fu; }
inline uint32_t stlr(uint32_t size, uint32_t rt, uint32_t rn) {
    return 0x089FFC00u | (size << 30) | (rn << 5) | rt;
}
// FP/SIMD loads and stores (Q registers)
inline uint32_t ldp_q(uint32_t rt, uint32_t rt2, uint32_t rn, int32_t off) {
    return 0xAD400000u | ((uint32_t(off / 16) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt;
}
inline uint32_t stp_q(uint32_t rt, uint32_t rt2, uint32_t rn, int32_t off) {
    return 0xAD000000u | ((uint32_t(off / 16) & 0x7f) << 15) | (rt2 << 10) | (rn << 5) | rt;
}
inline uint32_t ldr_q(uint32_t rt, uint32_t rn, uint32_t off) {
    return 0x3DC00000u | (((off >> 4) & 0xfff) << 10) | (rn << 5) | rt;
}
inline uint32_t str_q(uint32_t rt, uint32_t rn, uint32_t off) {
    return 0x3D800000u | (((off >> 4) & 0xfff) << 10) | (rn << 5) | rt;
}
// D register pairs with SP writeback (callee-saved d8-d15 in trampolines)
inline uint32_t stp_d_pre(uint32_t a, uint32_t b, int32_t off) {
    return 0x6D800000u | ((uint32_t(off / 8) & 0x7f) << 15) | (b << 10) | (31u << 5) | a;
}
inline uint32_t ldp_d_post(uint32_t a, uint32_t b, int32_t off) {
    return 0x6CC00000u | ((uint32_t(off / 8) & 0x7f) << 15) | (b << 10) | (31u << 5) | a;
}

enum Cond : uint32_t { EQ, NE, CS, CC, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL, NV };

// Materializes a 64-bit constant with MOVZ + MOVK.
inline void li(std::vector<uint32_t>& code, uint32_t rd, uint64_t v) {
    code.push_back(movz(rd, uint32_t(v & 0xffff), 0));
    for (uint32_t hw = 1; hw < 4; ++hw) {
        const uint32_t part = uint32_t(v >> (16 * hw)) & 0xffff;
        if (part) code.push_back(movk(rd, part, hw));
    }
}

}  // namespace a64
