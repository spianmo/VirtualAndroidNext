// SPDX-License-Identifier: GPL-2.0-or-later
//
// Integer data processing: every form runs as the same host instruction with
// its register fields renamed (pinned guest registers in place, the others
// through scratch registers loaded from and stored to van_cpu_state). The
// host implements the architecture, so results and NZCV are the guest's;
// only encodings the engine's emitter accepts are lowered (the others are
// UNDEFINED and stay on gadgets). ADR/ADRP compute from the binding's page
// VA at run time (abi.md §5, §19.11).
#include "gen.h"

namespace van::cg {

namespace {

// A register field of an instruction and how the form uses it.
struct Use {
    uint32_t lsb;
    bool read, write, sp;  // sp: 31 names SP (else the zero register)
};

// The register fields of a data-processing instruction; false when the
// encoding is one the engine's emitter rejects.
bool uses_of(const Insn& i, Use* u, int* n) {
    const uint32_t w = i.w, sf = w >> 31;
    const FormDesc* f = i.f;
    int k = 0;
    auto add = [&](uint32_t lsb, bool r, bool wr, bool sp) { u[k++] = {lsb, r, wr, sp}; };
    if (emitter_is(f, emit_addsub_imm)) {
        const bool s = bits(w, 29, 29);
        add(0, false, true, !s);
        add(5, true, false, true);
    } else if (emitter_is(f, emit_logic_imm)) {
        const uint32_t opc = bits(w, 30, 29), nbit = bits(w, 22, 22);
        if (!sf && nbit) return false;
        uint64_t wm, tm;
        if (!decode_bit_masks(nbit, bits(w, 15, 10), bits(w, 21, 16), true, sf ? 64 : 32, &wm, &tm))
            return false;
        add(0, false, true, opc != 3);
        add(5, true, false, false);
    } else if (emitter_is(f, emit_movw)) {
        if (!sf && bits(w, 22, 21) >= 2) return false;
        add(0, bits(w, 30, 29) == 3, true, false);
    } else if (emitter_is(f, emit_bitfield)) {
        const uint32_t nbit = bits(w, 22, 22), immr = bits(w, 21, 16), imms = bits(w, 15, 10);
        if (sf != nbit) return false;
        if (!sf && (immr >= 32 || imms >= 32)) return false;
        uint64_t wm, tm;
        if (!decode_bit_masks(nbit, imms, immr, false, sf ? 64 : 32, &wm, &tm)) return false;
        add(0, bits(w, 30, 29) == 1, true, false);
        add(5, true, false, false);
    } else if (emitter_is(f, emit_extr)) {
        if (sf != bits(w, 22, 22) || (!sf && bits(w, 15, 10) >= 32)) return false;
        add(0, false, true, false);
        add(5, true, false, false);
        add(16, true, false, false);
    } else if (emitter_is(f, emit_addsub_reg)) {
        if (bits(w, 23, 22) == 3 || (!sf && bits(w, 15, 10) >= 32)) return false;
        add(0, false, true, false);
        add(5, true, false, false);
        add(16, true, false, false);
    } else if (emitter_is(f, emit_addsub_ext)) {
        if (bits(w, 12, 10) > 4) return false;
        const bool s = bits(w, 29, 29);
        add(0, false, true, !s);
        add(5, true, false, true);
        add(16, true, false, false);
    } else if (emitter_is(f, emit_adc) || emitter_is(f, emit_csel) || emitter_is(f, emit_dp2)) {
        add(0, false, true, false);
        add(5, true, false, false);
        add(16, true, false, false);
    } else if (emitter_is(f, emit_logic_reg)) {
        if (!sf && bits(w, 15, 10) >= 32) return false;
        add(0, false, true, false);
        add(5, true, false, false);
        add(16, true, false, false);
    } else if (emitter_is(f, emit_ccmp)) {
        add(5, true, false, false);
        if (!bits(w, 11, 11)) add(16, true, false, false);
    } else if (emitter_is(f, emit_dp3)) {
        const uint32_t op31 = bits(w, 23, 21);
        if (op31 != 0 && op31 != 1 && op31 != 5 && op31 != 2 && op31 != 6) return false;
        add(0, false, true, false);
        add(5, true, false, false);
        add(16, true, false, false);
        if (op31 == 2 || op31 == 6) {
            if (bits(w, 14, 10) != 31) return false;  // SMULH/UMULH: Ra is (1)(1)(1)(1)(1)
        } else {
            add(10, true, false, false);
        }
    } else if (emitter_is(f, emit_dp1)) {
        add(0, false, true, false);
        add(5, true, false, false);
    } else {
        return false;
    }
    *n = k;
    return true;
}

}  // namespace

bool dp_regs(const Gen& g, const Insn& i, DpRegs* out) {
    Use u[4];
    int n = 0;
    *out = DpRegs{};
    if (i.cls != Cls::kDp || !uses_of(i, u, &n)) return false;
    const uint32_t w = i.w;
    for (int k = 0; k < n; ++k) {
        const uint32_t r = (w >> u[k].lsb) & 31;
        if (r == 31 && !u[k].sp) continue;  // the zero register
        if (u[k].read) out->read |= 1u << r;
        if (u[k].write) out->write |= 1u << r;
        if (g.pinned() && g.hreg(r) == kNoReg) out->scratch = true;
    }
    // a pointer kept through: ADD/SUB (immediate, shifted and extended
    // register) and logical immediates from Rn, MOV (ORR Xd, XZR, Xm) from Rm
    const FormDesc* f = i.f;
    if (emitter_is(f, emit_addsub_imm) || emitter_is(f, emit_addsub_ext) || emitter_is(f, emit_addsub_reg) ||
        emitter_is(f, emit_logic_imm))
        out->from = bits(w, 9, 5);
    else if (emitter_is(f, emit_logic_reg) && bits(w, 30, 29) == 1 && !bits(w, 21, 21) && bits(w, 9, 5) == 31 &&
             bits(w, 15, 10) == 0)
        out->from = bits(w, 20, 16);
    if (out->from == 31 && !(emitter_is(f, emit_addsub_imm) || emitter_is(f, emit_addsub_ext))) out->from = -1;
    // an immediate shifted by 12 moves the pointer to another page (ART's
    // stack overflow probe sub x16, sp, #0x2000): a new pointer
    if (emitter_is(f, emit_addsub_imm) && bits(w, 22, 22) && bits(w, 21, 10)) out->from = -1;
    return true;
}

bool classify_int(Insn& i) {
    if (emitter_is(i.f, emit_adr)) {
        i.cls = Cls::kAdr;
        return true;
    }
    Use u[4];
    int n = 0;
    if (!uses_of(i, u, &n)) return false;
    i.cls = Cls::kDp;
    return true;
}

void lower_dp(Gen& g, const Insn& i) {
    Use u[4];
    int n = 0;
    if (!uses_of(i, u, &n)) std::abort();
    Scratch s = scratch_for(g, false);
    // guest register of each field, and its host register
    struct Fld {
        uint32_t guest;  // 0-31 (31: SP when sp, else ZR)
        Reg h = kZR;
        bool loaded = false;
    } fl[4];
    for (int k = 0; k < n; ++k) fl[k].guest = (i.w >> u[k].lsb) & 31;
    // sources (and read-write destinations) first; one load per register
    for (int k = 0; k < n; ++k) {
        if (!u[k].read) continue;
        const uint32_t r = fl[k].guest;
        bool done = false;
        for (int j = 0; j < k; ++j)
            if (u[j].read && fl[j].guest == r && u[j].sp == u[k].sp) {
                fl[k].h = fl[j].h;
                fl[k].loaded = fl[j].loaded;
                done = true;
            }
        if (done) continue;
        if (r == 31 && !u[k].sp) continue;  // zero register: field stays 31
        const uint32_t h = g.hreg(r);
        if (h != kNoReg) {
            fl[k].h = R(h);
        } else {
            fl[k].h = s.get();
            fl[k].loaded = true;
            g.a.ldr_u(3, fl[k].h, kState, state_off(r));
        }
    }
    // the destination (fields that are only written)
    uint32_t store = kNoReg;
    Reg dst = kZR;
    for (int k = 0; k < n; ++k) {
        if (!u[k].write) continue;
        const uint32_t r = fl[k].guest;
        if (u[k].read) {  // read-write: same host register as its read
            dst = fl[k].h;
            if (fl[k].loaded) store = r;
            continue;
        }
        if (r == 31 && !u[k].sp) {
            fl[k].h = kZR;
            continue;
        }
        const uint32_t h = g.hreg(r);
        if (h != kNoReg) {
            fl[k].h = R(h);
        } else {
            // a scratch: a free one, or one of the loaded sources (the host
            // reads every source before it writes)
            if (!s.free.empty()) {
                fl[k].h = s.get();
            } else {
                for (int j = 0; j < n; ++j)
                    if (fl[j].loaded) {
                        fl[k].h = fl[j].h;
                        break;
                    }
            }
            store = r;
        }
        dst = fl[k].h;
    }
    uint32_t w = i.w;
    for (int k = 0; k < n; ++k) w = (w & ~(31u << u[k].lsb)) | (fl[k].h.n() << u[k].lsb);
    // every field came from a Reg
    g.a.renamed(w, {});
    if (store != kNoReg) g.a.str_u(3, dst, kState, state_off(store));
}

void lower_adr(Gen& g, const Insn& i) {
    const uint32_t rd = bits(i.w, 4, 0);
    if (rd == 31) return;  // writes XZR
    const int64_t imm = sext((bits(i.w, 23, 5) << 2) | bits(i.w, 30, 29), 21);
    const int64_t off = (i.w >> 31) ? imm * 4096 : int64_t(g.cur) * 4 + imm;
    Scratch s = scratch_for(g, false);
    Dst d = rd_dst(g, rd, false, s);
    Reg tmp = d.h == kS16 ? kS17 : kS16;
    if (!g.pinned()) tmp = s.get();
    g.pc_value(d.h, off, tmp);
    commit(g, d);
}

}  // namespace van::cg
