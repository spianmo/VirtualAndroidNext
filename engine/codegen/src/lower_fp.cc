// SPDX-License-Identifier: GPL-2.0-or-later
//
// FP and Advanced SIMD, phase 1 (abi.md §15): the guest V registers stay in
// van_cpu_state. An instruction loads the V registers it names into host
// v0-v7 (one host register per distinct guest register, lists kept
// consecutive), runs as the host instruction with its fields renamed
// (general registers as for integer code), and stores its destination back
// whole (a scalar or 64-bit write zeroes the rest of the host register, so
// the stored 128 bits are exact). Results, NZCV, FPSR's cumulative flags and
// FPCR's modes are the host's under the guest's FPCR (installed for the
// run). Only encodings the engine's emitters accept are lowered.
//
// Loads and stores: the address and probe of integer accesses (SP window and
// alignment included), then the host FP/SIMD load or store between [x16, x17]
// (or [x16] for pairs and structures) and the host V registers; structures
// probe their whole extent (a page-crossing one stays on gadgets).
#include <algorithm>

#include "gen.h"

namespace van::cg {

namespace {

constexpr uint32_t kV = VAN_ST_V;  // guest V registers in van_cpu_state
constexpr uint64_t kUntag = 0x00ffffffffffffffull;

const FpInfo* info_of(const FormDesc* f) {
    const int i = kFpInfoOf(form_id(f));
    return i < 0 ? nullptr : &kFpInfo[i];
}

bool has_stub(const FpInfo& fi, uint32_t insn) {
    const uint32_t key = insn & ~fi.regmask;
    const uint32_t* lo = kFpKeys + fi.first;
    const uint32_t* hi = lo + fi.count;
    const uint32_t* it = std::lower_bound(lo, hi, key);
    return it != hi && *it == key;
}

enum class FpKind : uint8_t { kNone, kDp, kLdSt, kStruct };

FpKind kind_of(const Insn& i) {
    const FormDesc* f = i.f;
    const uint32_t w = i.w;
    const FpInfo* fi = info_of(f);
    if (emitter_is(f, emit_fp)) {
        if (!fi || fi->fam == G_COUNT || !has_stub(*fi, w)) return FpKind::kNone;
        if (form_id(f) == F_TBL || form_id(f) == F_TBX) return FpKind::kDp;
        return FpKind::kDp;
    }
    if (emitter_is(f, emit_fccmp)) {
        const uint32_t ftype = bits(w, 23, 22), e = bits(w, 4, 4);
        if (ftype == 2) return FpKind::kNone;
        const int k = kFpInfoOf(e ? F_FCMPE : F_FCMP);
        if (k < 0 || !has_stub(kFpInfo[k], 0x1e202000u | (ftype << 22) | (e << 4))) return FpKind::kNone;
        return FpKind::kDp;
    }
    if (emitter_is(f, emit_fmov_imm)) return bits(w, 23, 22) == 2 ? FpKind::kNone : FpKind::kDp;
    if (emitter_is(f, emit_fp_modimm)) {
        if (!bits(w, 11, 11) && bits(w, 15, 12) == 15 && bits(w, 29, 29) && !bits(w, 30, 30)) return FpKind::kNone;
        return FpKind::kDp;
    }
    if (emitter_is(f, emit_vldst)) {
        if (form_id(f) == F_LDR_v_lit) return bits(w, 31, 30) == 3 ? FpKind::kNone : FpKind::kLdSt;
        if (bits(w, 29, 27) == 5) return bits(w, 31, 30) == 3 ? FpKind::kNone : FpKind::kLdSt;
        if (bits(w, 23, 23) && bits(w, 31, 30)) return FpKind::kNone;
        if (bits(w, 24, 24)) return FpKind::kLdSt;
        if (bits(w, 21, 21)) return (bits(w, 15, 13) & 2) ? FpKind::kLdSt : FpKind::kNone;
        return bits(w, 11, 10) == 2 ? FpKind::kNone : FpKind::kLdSt;
    }
    if (emitter_is(f, emit_vstruct)) return fi && has_stub(*fi, w) ? FpKind::kStruct : FpKind::kNone;
    return FpKind::kNone;
}

// Guest V register -> host V register for one instruction.
struct VMap {
    uint32_t guest[8];
    uint32_t n = 0;
    uint32_t host_of(uint32_t g) {
        for (uint32_t k = 0; k < n; ++k)
            if (guest[k] == g) return k;
        guest[n] = g;
        return n++;
    }
    void load(Gen& g) const {
        for (uint32_t k = 0; k < n; ++k) g.a.ldr_q(VReg{k}, kState, kV + 16 * guest[k]);
    }
    void store(Gen& g, uint32_t host) const { g.a.str_q(VReg{host}, kState, kV + 16 * guest[host]); }
};

void lower_dp_fp(Gen& g, const Insn& i) {
    const uint32_t w = i.w;
    const FormDesc* f = i.f;
    const FpInfo* fi = info_of(f);
    VMap vm;
    Scratch s = scratch_for(g, false);
    uint32_t insn = w;
    auto setf = [&](uint32_t lsb, uint32_t width, uint32_t v) {
        const uint32_t m = ((1u << width) - 1) << lsb;
        insn = (insn & ~m) | ((v << lsb) & m);
    };
    int vd = -1;  // host V register of the destination
    Dst gd;       // general destination
    bool gd_used = false;
    const FormId id = form_id(f);
    if (id == F_TBL || id == F_TBX) {
        // the table list first (consecutive host registers), then the index and Vd
        const uint32_t len = bits(w, 14, 13) + 1, rn = bits(w, 9, 5);
        for (uint32_t k = 0; k < len; ++k) vm.host_of((rn + k) & 31);
        const uint32_t hi = vm.host_of(bits(w, 20, 16));
        const uint32_t hd = vm.host_of(bits(w, 4, 0));
        setf(5, 5, 0);
        setf(16, 5, hi);
        setf(0, 5, hd);
        vd = int(hd);
    } else if (emitter_is(f, emit_fccmp)) {
        setf(5, 5, vm.host_of(bits(w, 9, 5)));
        setf(16, 5, vm.host_of(bits(w, 20, 16)));
    } else if (emitter_is(f, emit_fmov_imm) || emitter_is(f, emit_fp_modimm)) {
        const uint32_t h = vm.host_of(bits(w, 4, 0));
        setf(0, 5, h);
        vd = int(h);
    } else {
        if (!fi) std::abort();
        // V roles in byte order (destination first), then general roles
        for (const FpRole& r : fi->roles) {
            if (!r.width || r.kind != 1) continue;
            const uint32_t h = vm.host_of((w >> r.lsb) & ((1u << r.width) - 1));
            setf(r.lsb, r.width, h);
            if (r.byte == 0) vd = int(h);
        }
    }
    vm.load(g);
    // general registers
    if (fi && id != F_TBL && id != F_TBX && !emitter_is(f, emit_fccmp) && !emitter_is(f, emit_fmov_imm) &&
        !emitter_is(f, emit_fp_modimm)) {
        for (const FpRole& r : fi->roles) {
            if (!r.width || (r.kind != 2 && r.kind != 3)) continue;
            const uint32_t gr = (w >> r.lsb) & 31;
            if (r.kind == 2) {
                const Reg h = rd_src(g, gr, false, s);
                setf(r.lsb, 5, h.n());
            } else {
                gd = rd_dst(g, gr, false, s);
                gd_used = true;
                setf(r.lsb, 5, gd.h.n());
            }
        }
    }
    g.a.renamed(insn, {});
    if (vd >= 0) vm.store(g, uint32_t(vd));
    if (gd_used) commit(g, gd);
}

// ---- loads and stores ----

enum class Mode : uint8_t { kOff, kPre, kPost, kReg, kLit };

struct VAcc {
    bool pair = false, store = false;
    uint32_t lg = 0;  // log2 bytes of one register
    uint32_t rt = 0, rt2 = 0, rn = 0, rm = 0;
    Mode mode = Mode::kOff;
    int64_t off = 0;
    uint32_t ext = 0, amt = 0;
    uint32_t host = 0;
};

VAcc decode_vacc(const Insn& i) {
    const uint32_t w = i.w;
    VAcc a;
    a.rt = bits(w, 4, 0);
    a.rn = bits(w, 9, 5);
    if (form_id(i.f) == F_LDR_v_lit) {
        const uint32_t opc = bits(w, 31, 30);
        a.mode = Mode::kLit;
        a.lg = opc + 2;
        a.off = sext(bits(w, 23, 5), 19) * 4;
        // LDR (register), SIMD&FP: S (size 10, opc 01), D (11, 01), Q (00, 11)
        a.host = opc == 0 ? 0xBC606800u : opc == 1 ? 0xFC606800u : 0x3CE06800u;
        return a;
    }
    if (bits(w, 29, 27) == 5) {
        const uint32_t opc = bits(w, 31, 30), cls = bits(w, 25, 23);
        a.pair = true;
        a.store = !bits(w, 22, 22);
        a.rt2 = bits(w, 14, 10);
        a.lg = opc + 2;
        a.off = sext(bits(w, 21, 15), 7) * (int64_t(1) << a.lg);
        a.mode = cls == 1 ? Mode::kPost : cls == 3 ? Mode::kPre : Mode::kOff;
        a.host = (w & 0xC0400000u) | 0x2D000000u;  // LDP/STP (SIMD&FP), signed offset 0
        return a;
    }
    const uint32_t size = bits(w, 31, 30), o1 = bits(w, 23, 23), l = bits(w, 22, 22);
    a.store = !l;
    a.lg = o1 ? 4 : size;
    a.host = 0x3C206800u | (size << 30) | (o1 << 23) | (l << 22);  // LDR/STR (register), SIMD&FP
    if (bits(w, 24, 24)) {
        a.mode = Mode::kOff;
        a.off = int64_t(bits(w, 21, 10)) << a.lg;
    } else if (bits(w, 21, 21)) {
        a.mode = Mode::kReg;
        a.rm = bits(w, 20, 16);
        a.ext = bits(w, 15, 13);
        a.amt = bits(w, 12, 12) ? a.lg : 0;
    } else {
        const uint32_t m = bits(w, 11, 10);
        a.mode = m == 1 ? Mode::kPost : m == 3 ? Mode::kPre : Mode::kOff;
        a.off = sext(bits(w, 20, 12), 9);
    }
    return a;
}

void emit_vaddress(Gen& g, const VAcc& a) {
    if (a.mode == Mode::kLit) {
        g.pc_value(kS16, int64_t(g.cur) * 4 + a.off, kS17);
        return;
    }
    if (a.mode == Mode::kReg) {
        Reg b = kS16;
        const uint32_t hb = g.hreg(a.rn);
        if (hb != kNoReg) b = R(hb);
        else g.a.ldr_u(3, kS16, kState, state_off(a.rn));
        Reg m = kZR;
        if (a.rm != 31) {
            const uint32_t h = g.hreg(a.rm);
            if (h != kNoReg) m = R(h);
            else {
                g.a.ldr_u(3, kS17, kState, state_off(a.rm));
                m = kS17;
            }
        }
        g.a.add_ext(kS16, b, m, Ext(a.ext), a.amt);
        g.a.and_imm(true, kS16, kS16, kUntag);
        return;
    }
    addr_imm(g, a.rn, a.mode == Mode::kPost ? 0 : a.off);
}

void writeback(Gen& g, uint32_t rn, int64_t off, uint32_t rm) {
    // rm != kNoReg: base += Xm (structures); else base += off
    const uint32_t hb = g.hreg(rn);
    Reg b = kS16;
    if (hb != kNoReg) b = R(hb);
    else g.a.ldr_u(3, kS16, kState, state_off(rn));
    if (rm != kNoReg) {
        Reg m = kZR;
        const uint32_t h = rm == 31 ? 31u : g.hreg(rm);
        if (h == kNoReg) {
            g.a.ldr_u(3, kS17, kState, state_off(rm));
            m = kS17;
        } else if (h != 31) {
            m = R(h);
        }
        g.a.add_reg(true, b, b, m);
    } else {
        g.a.add_any(b, b, off, kS17);
    }
    if (hb == kNoReg) g.a.str_u(3, kS16, kState, state_off(rn));
}

// slot: the page-memo slot of the base register (kNoMemo for literals).
template <typename Addr>
void probe_access(Gen& g, uint32_t slot, bool sp, uint32_t bytes, bool store, Addr addr) {
    Asm& a = g.a;
    if (sp) sp_check(g);
    const Label start = a.label();
    a.bind(start);
    addr();
    probe(g, start, bytes, store, 0, nullptr, slot);
}

void lower_vldst(Gen& g, const Insn& i) {
    Asm& a = g.a;
    const VAcc acc = decode_vacc(i);
    const uint32_t bytes = (acc.pair ? 2u : 1u) << acc.lg;
    const bool sp = acc.mode != Mode::kLit && acc.rn == 31;
    probe_access(g, acc.mode == Mode::kLit ? kNoMemo : memo_slot(g, acc.rn), sp, bytes, acc.store,
                 [&] { emit_vaddress(g, acc); });
    if (acc.pair) {
        a.add_reg(true, kS16, kS16, kS17);
        if (acc.store) {
            a.ldr_q(VReg{0}, kState, kV + 16 * acc.rt);
            a.ldr_q(VReg{1}, kState, kV + 16 * acc.rt2);
        }
        a.renamed_v(acc.host, {{5, kS16}}, {{0, 0}, {10, 1}});
        if (!acc.store) {
            a.str_q(VReg{0}, kState, kV + 16 * acc.rt);
            a.str_q(VReg{1}, kState, kV + 16 * acc.rt2);
        }
    } else {
        if (acc.store) a.ldr_q(VReg{0}, kState, kV + 16 * acc.rt);
        a.renamed_v(acc.host, {{5, kS16}, {16, kS17}}, {{0, 0}});
        if (!acc.store) a.str_q(VReg{0}, kState, kV + 16 * acc.rt);
    }
    if ((acc.mode == Mode::kPre || acc.mode == Mode::kPost) && acc.off) writeback(g, acc.rn, acc.off, kNoReg);
}

void lower_vstruct(Gen& g, const Insn& i) {
    Asm& a = g.a;
    const uint32_t w = i.w;
    const FpInfo* fi = info_of(i.f);
    const uint32_t q = bits(w, 30, 30), size = bits(w, 11, 10), l = bits(w, 22, 22);
    uint32_t k, bytes;
    if (!bits(w, 24, 24)) {
        k = fi->nregs;
        bytes = k * (q ? 16 : 8);
    } else {
        const uint32_t opc = bits(w, 15, 13);
        k = (((opc & 1) << 1) | bits(w, 21, 21)) + 1;
        const uint32_t esize = (opc >> 1) == 0 ? 1 : (opc >> 1) == 1 ? 2
                               : (opc >> 1) == 2 ? ((size & 1) ? 8 : 4) : (1u << size);
        bytes = k * esize;
    }
    const uint32_t rt = bits(w, 4, 0), rn = bits(w, 9, 5), rm = bits(w, 20, 16);
    const bool post = bits(w, 23, 23);
    probe_access(g, memo_slot(g, rn), rn == 31, bytes, !l, [&] { addr_imm(g, rn, 0); });
    a.add_reg(true, kS16, kS16, kS17);
    for (uint32_t r = 0; r < k; ++r) a.ldr_q(VReg{r}, kState, kV + 16 * ((rt + r) & 31));
    uint32_t host = w & ~(1u << 23) & ~(31u << 16);  // the form without post-index
    a.renamed_v(host, {{5, kS16}}, {{0, 0}});
    if (l)
        for (uint32_t r = 0; r < k; ++r) a.str_q(VReg{r}, kState, kV + 16 * ((rt + r) & 31));
    if (post) writeback(g, rn, int64_t(bytes), rm == 31 ? kNoReg : rm);
    (void)host;
}

}  // namespace

bool classify_fp(Insn& i) {
    switch (kind_of(i)) {
    case FpKind::kNone: return false;
    case FpKind::kDp: i.cls = Cls::kFp; return true;
    case FpKind::kLdSt:
    case FpKind::kStruct: i.cls = Cls::kFpMem; return true;
    }
    return false;
}

void lower_fp(Gen& g, const Insn& i) { lower_dp_fp(g, i); }

void lower_fpmem(Gen& g, const Insn& i) {
    if (kind_of(i) == FpKind::kStruct) lower_vstruct(g, i);
    else lower_vldst(g, i);
}

}  // namespace van::cg
