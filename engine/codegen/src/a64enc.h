// SPDX-License-Identifier: GPL-2.0-or-later
//
// A64 host encoder of the native-unit generator. Every general register an
// emitted word names comes from a Reg, and a Reg can only be made by R(),
// which refuses host register 18 (Darwin reserves it): the refusal is
// structural, not a check of finished code. Labels and three streams (hot
// guest code, rare guest code, cold stubs) are resolved by finish(), which
// lays them out as two parts that may be placed apart: the hot part (a
// header word, the hot code, its island) and the cold part (the rare code,
// the stubs, its island). A conditional branch or TBZ from one part to the
// other goes through a veneer (`b target`) in its own part's island, so the
// only branches between the parts are B and BL (+-128 MiB), listed as
// relocations.
#pragma once

#include <cstdint>
#include <initializer_list>
#include <vector>

namespace van::cg {

// A host general register (0-30) or register 31 (XZR or SP, by the field).
class Reg {
public:
    constexpr uint32_t n() const { return n_; }
    constexpr bool operator==(const Reg& o) const { return n_ == o.n_; }
    constexpr bool operator!=(const Reg& o) const { return n_ != o.n_; }

private:
    constexpr explicit Reg(uint32_t n) : n_(n) {}
    uint32_t n_;
    friend Reg R(uint32_t n);
    friend constexpr Reg reg31();
};

// Aborts for 18 and for anything above 31.
Reg R(uint32_t n);
constexpr Reg reg31() { return Reg(31); }
inline const Reg kZR = reg31();  // in a field where 31 is the zero register
inline const Reg kSP = reg31();  // in a field where 31 is SP (host SP: only the test runtime)

// Region roles (abi.md §3).
inline const Reg kState = R(20), kRtlb = R(23), kWtlb = R(24), kVcpu = R(25), kBudget = R(26),
                 kBinding = R(27), kS16 = R(16), kS17 = R(17), kS30 = R(30);

// A V register field (0-31); never a general register.
struct VReg {
    uint32_t n;
};

enum Cond : uint32_t { EQ, NE, HS, LO, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };
inline Cond invert(Cond c) { return Cond(uint32_t(c) ^ 1); }

// Extend/shift option of ADD/SUB (extended register) and register-offset loads.
enum Ext : uint32_t { UXTB, UXTH, UXTW, UXTX, SXTB, SXTH, SXTW, SXTX };
enum Shift : uint32_t { LSL, LSR, ASR, ROR };

// The N:immr:imms encoding of a logical immediate, or false.
bool encode_bitmask(uint64_t imm, bool sf, uint32_t* nrs);

struct Label {
    uint32_t id = UINT32_MAX;
    bool valid() const { return id != UINT32_MAX; }
};

class Asm {
public:
    // kHot: guest code the profile shows running; kRare: guest code it does
    // not; kCold: stubs (misses, exits, polls, slow paths). kHot is the hot
    // part, kRare and kCold the cold part.
    enum Sec : uint8_t { kHot, kCold, kRare };

    Asm();
    void hot() { sec_ = kHot; }
    void cold() { sec_ = kCold; }
    void rare() { sec_ = kRare; }
    void set_section(Sec s) { sec_ = s; }
    Sec section() const { return sec_; }

    Label label();
    void bind(Label l);
    bool bound(Label l) const { return l.valid() && labels_[l.id].sec != kNone; }
    // Position of the next word of the current section.
    uint32_t here() const { return uint32_t(cur().size()); }

    // Raw word: only words whose register fields are already checked (the
    // emitters below and renamed()).
    void word(uint32_t w) { cur().push_back(w); }

    // A guest instruction word with the given 5-bit register fields replaced.
    struct Field {
        uint32_t lsb;
        Reg r;
    };
    void renamed(uint32_t insn, std::initializer_list<Field> fields);
    // FP/SIMD form with V fields renamed (and general fields as Field).
    void renamed_v(uint32_t insn, std::initializer_list<Field> gpr,
                   std::initializer_list<std::pair<uint32_t, uint32_t>> vfields);

    // ---- data processing ----
    void add_imm(bool sf, Reg rd, Reg rn, uint32_t imm12, bool lsl12 = false, bool s = false);
    void sub_imm(bool sf, Reg rd, Reg rn, uint32_t imm12, bool lsl12 = false, bool s = false);
    // rd = rn + imm for any 64-bit imm, using tmp when it does not fit two adds
    void add_any(Reg rd, Reg rn, int64_t imm, Reg tmp);
    void add_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh = LSL, uint32_t amt = 0);
    void sub_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh = LSL, uint32_t amt = 0);
    void add_ext(Reg rd, Reg rn, Reg rm, Ext ext, uint32_t amt);
    bool and_imm(bool sf, Reg rd, Reg rn, uint64_t imm);
    bool eor_imm(bool sf, Reg rd, Reg rn, uint64_t imm);
    void and_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh = LSL, uint32_t amt = 0);
    void orr_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh = LSL, uint32_t amt = 0);
    void eor_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh = LSL, uint32_t amt = 0);
    void bic_reg(bool sf, Reg rd, Reg rn, Reg rm);
    void mov(Reg rd, Reg rm) { orr_reg(true, rd, kZR, rm); }
    void mov_sp(Reg rd, Reg rn) { add_imm(true, rd, rn, 0); }
    void neg(Reg rd, Reg rm) { sub_reg(true, rd, kZR, rm); }
    void movz(bool sf, Reg rd, uint32_t imm16, uint32_t hw);
    void movk(bool sf, Reg rd, uint32_t imm16, uint32_t hw);
    void movn(bool sf, Reg rd, uint32_t imm16, uint32_t hw);
    void mov_imm(Reg rd, uint64_t v);  // any 64-bit value
    void ubfm(bool sf, Reg rd, Reg rn, uint32_t immr, uint32_t imms);
    void sbfm(bool sf, Reg rd, Reg rn, uint32_t immr, uint32_t imms);
    void bfm(bool sf, Reg rd, Reg rn, uint32_t immr, uint32_t imms);
    void ubfx(Reg rd, Reg rn, uint32_t lsb, uint32_t width) { ubfm(true, rd, rn, lsb, lsb + width - 1); }
    void sbfx(Reg rd, Reg rn, uint32_t lsb, uint32_t width) { sbfm(true, rd, rn, lsb, lsb + width - 1); }
    void bfxil(Reg rd, Reg rn, uint32_t lsb, uint32_t width) { bfm(true, rd, rn, lsb, lsb + width - 1); }
    void lsr(Reg rd, Reg rn, uint32_t sh) { ubfm(true, rd, rn, sh, 63); }
    void lsl(Reg rd, Reg rn, uint32_t sh) { ubfm(true, rd, rn, (64 - sh) & 63, 63 - sh); }
    void sxt(bool sf, Reg rd, Reg rn, uint32_t bits) { sbfm(sf, rd, rn, 0, bits - 1); }

    // ---- loads and stores (general registers); size = log2 bytes ----
    void ldr_u(uint32_t size, Reg rt, Reg rn, uint32_t off);  // unsigned scaled offset (bytes)
    void str_u(uint32_t size, Reg rt, Reg rn, uint32_t off);
    void ldp(bool x, Reg a, Reg b, Reg rn, int32_t off);      // signed scaled offset (bytes)
    void stp(bool x, Reg a, Reg b, Reg rn, int32_t off);
    void stp_pre(Reg a, Reg b, Reg rn, int32_t off);
    void ldp_post(Reg a, Reg b, Reg rn, int32_t off);
    // register offset [rn, rm{, lsl #size}]
    void ldr_r(uint32_t size, Reg rt, Reg rn, Reg rm, bool scaled = false);
    void ldrh_r(Reg rt, Reg rn, Reg rm, bool scaled);
    void ldr_q(VReg t, Reg rn, uint32_t off);  // unsigned offset, multiple of 16
    void str_q(VReg t, Reg rn, uint32_t off);
    void stp_d_pre(uint32_t a, uint32_t b, Reg rn, int32_t off);
    void ldp_d_post(uint32_t a, uint32_t b, Reg rn, int32_t off);

    // ---- branches ----
    void b(Label l);
    void bl(Label l);
    void bcond(Cond c, Label l);
    void cbz(bool sf, Reg rt, Label l);
    void cbnz(bool sf, Reg rt, Label l);
    void tbz(Reg rt, uint32_t bit, Label l);
    void tbnz(Reg rt, uint32_t bit, Label l);
    void br(Reg rn);
    void blr(Reg rn);
    void ret(Reg rn);
    void adr(Reg rd, Label l);

    // ---- system ----
    void mrs(Reg rt, uint32_t sysreg);  // sysreg = o0:op1:CRn:CRm:op2 (15 bits)
    void msr(uint32_t sysreg, Reg rt);
    void isb() { word(0xD5033FDFu); }
    void brk(uint32_t imm16) { word(0xD4200000u | ((imm16 & 0xffff) << 5)); }
    void nop() { word(0xD503201Fu); }

    // Lays the code out contiguously, the hot part then the cold part
    // (header word, hot code, hot island; rare code, stubs, cold island), and
    // resolves labels for that layout. relocs: the word offsets of the B and
    // BL whose target lies in the other part. False when a branch is out of
    // range (or an ADR would cross the parts). Offsets are in words from the
    // start.
    bool finish(std::vector<uint32_t>* out, std::vector<uint32_t>* relocs);
    uint32_t offset_of(Label l) const;  // valid after finish
    // Word offset in the finished code of position pos of section s (after finish).
    uint32_t place(Sec s, uint32_t pos) const {
        switch (s) {
        case kHot: return 1 + pos;
        case kRare: return hot_part_ + pos;
        default: return hot_part_ + uint32_t(rare_.size()) + pos;
        }
    }
    // Words of the hot part (header, hot code, its island), after finish.
    uint32_t hot_part() const { return hot_part_; }
    // Veneers in the two islands, after finish.
    uint32_t veneers() const { return veneers_; }
    uint32_t section_words(Sec s) const { return uint32_t(s == kHot ? hot_.size() : s == kRare ? rare_.size() : cold_.size()); }

private:
    static constexpr uint8_t kNone = 3;
    enum FixKind : uint8_t { kB26, kB19, kB14, kAdr };
    struct LabelPos {
        uint8_t sec = kNone;
        uint32_t pos = 0;
    };
    struct Fix {
        uint8_t sec;
        FixKind kind;
        uint32_t pos;
        uint32_t label;
    };
    std::vector<uint32_t>& cur() { return sec_ == kHot ? hot_ : sec_ == kRare ? rare_ : cold_; }
    const std::vector<uint32_t>& cur() const { return sec_ == kHot ? hot_ : sec_ == kRare ? rare_ : cold_; }
    void fix(FixKind k, Label l, uint32_t w);

    Sec sec_ = kHot;
    std::vector<uint32_t> hot_, cold_, rare_;
    std::vector<LabelPos> labels_;
    std::vector<Fix> fixes_;
    uint32_t hot_part_ = 0, veneers_ = 0;
};

// Sysreg numbers (o0:op1:CRn:CRm:op2) the generator uses.
constexpr uint32_t sysreg(uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) {
    return (1u << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
}
constexpr uint32_t kSysNzcv = sysreg(3, 4, 2, 0), kSysFpcr = sysreg(3, 4, 4, 0),
                   kSysFpsr = sysreg(3, 4, 4, 1), kSysCntfrq = sysreg(3, 14, 0, 0),
                   kSysCntvct = sysreg(3, 14, 0, 2), kSysTpidr = sysreg(3, 13, 0, 2);

}  // namespace van::cg
