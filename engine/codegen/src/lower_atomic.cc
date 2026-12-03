// SPDX-License-Identifier: GPL-2.0-or-later
//
// Exclusives and LSE atomics with the gadgets' semantics (engine/README.md,
// "Exclusives and atomics"; abi.md §14). LDXR/LDAXR: alignment, read probe,
// the host load-exclusive at the host address, then the monitor {untagged
// va, host address, size, value} in van_cpu_state. STXR/STLXR: alignment, the
// monitor's va and size, the write probe, its host address, then a host CAS
// (CASL for STLXR) of the observed value; any mismatch or a failed CAS gives
// status 1 without an access; every store-exclusive opens the monitor. LSE:
// alignment, write probe, the same host instruction at the host address.
// LDXP/STXP and CASP stay on gadgets (phase 1).
#include "gen.h"

namespace van::cg {

namespace {

void align(Gen& g, uint32_t bytes) {
    if (bytes <= 1) return;
    g.a.and_imm(true, kS30, kS16, bytes - 1);
    g.a.cbnz(true, kS30, g.step(g.cur));
}

}  // namespace

bool classify_atomic(Insn& i) {
    const uint32_t w = i.w, rt = bits(w, 4, 0), rn = bits(w, 9, 5), rs = bits(w, 20, 16);
    if (emitter_is(i.f, emit_ldxr)) {
        i.cls = Cls::kExcl;
        return true;
    }
    if (emitter_is(i.f, emit_stxr)) {
        // A status register that is also the transfer or base register
        // (CONSTRAINED UNPREDICTABLE) gets the gadget's order: Rt and Rn
        // are read before the status is written.
        (void)rt;
        (void)rn;
        (void)rs;
        i.cls = Cls::kExcl;
        return true;
    }
    if (emitter_is(i.f, emit_lse) || emitter_is(i.f, emit_cas)) {
        i.cls = Cls::kLse;
        return true;
    }
    return false;
}

void lower_excl(Gen& g, const Insn& i) {
    Asm& a = g.a;
    const uint32_t w = i.w, size = bits(w, 31, 30), bytes = 1u << size;
    const uint32_t rt = bits(w, 4, 0), rn = bits(w, 9, 5), o0 = bits(w, 15, 15);
    const Label start = a.label();
    if (emitter_is(i.f, emit_ldxr)) {
        if (rn == 31) sp_check(g);
        a.bind(start);
        addr_imm(g, rn, 0);
        align(g, bytes);
        probe(g, start, bytes, false, 0, nullptr, memo_slot(g, rn));
        a.add_reg(true, kS17, kS16, kS17);
        const uint32_t h = rt == 31 ? kNoReg : g.hreg(rt);
        const Reg v = h == kNoReg ? kS30 : R(h);
        a.renamed((o0 ? 0x085FFC00u : 0x085F7C00u) | (size << 30), {{0, v}, {5, kS17}});
        a.stp(true, kS16, kS17, kState, VAN_ST_MON_VA);
        a.movz(true, kS16, bytes, 0);
        a.str_u(3, kS16, kState, VAN_ST_MON_SIZE);
        a.str_u(3, v, kState, VAN_ST_MON_VAL);
        if (h == kNoReg && rt != 31) a.str_u(3, v, kState, state_off(rt));
        return;
    }
    // STXR/STLXR
    const uint32_t rs = bits(w, 20, 16);
    if (rn == 31) sp_check(g);
    const Label fail = a.label(), done = a.label();
    a.bind(start);
    addr_imm(g, rn, 0);
    align(g, bytes);
    a.ldr_u(3, kS30, kState, VAN_ST_MON_VA);
    a.eor_reg(true, kS30, kS30, kS16);
    a.cbnz(true, kS30, fail);
    a.ldr_u(3, kS30, kState, VAN_ST_MON_SIZE);
    if (!a.eor_imm(true, kS30, kS30, bytes)) std::abort();
    a.cbnz(true, kS30, fail);
    probe(g, start, bytes, true, 0, nullptr, memo_slot(g, rn));
    a.add_reg(true, kS17, kS16, kS17);
    a.ldr_u(3, kS30, kState, VAN_ST_MON_HOST);
    a.eor_reg(true, kS30, kS30, kS17);
    a.cbnz(true, kS30, fail);
    a.ldr_u(3, kS16, kState, VAN_ST_MON_VAL);
    const uint32_t ht = rt == 31 ? 31 : g.hreg(rt);
    Reg vt = kZR;
    if (ht == kNoReg) {
        a.ldr_u(3, kS30, kState, state_off(rt));
        vt = kS30;
    } else if (ht != 31) {
        vt = R(ht);
    }
    // CAS{L} of the observed value: size, 001000 1 0 1 Rs o0 11111 Rn Rt
    a.renamed(0x08A07C00u | (size << 30) | (o0 << 15), {{16, kS16}, {5, kS17}, {0, vt}});
    a.ldr_u(3, kS30, kState, VAN_ST_MON_VAL);
    a.eor_reg(true, kS16, kS16, kS30);
    a.cbnz(true, kS16, fail);
    // success: status 0, monitor open
    const uint32_t hs = rs == 31 ? 31 : g.hreg(rs);
    if (hs == kNoReg) a.str_u(3, kZR, kState, state_off(rs));
    else if (hs != 31) a.movz(true, R(hs), 0, 0);
    a.str_u(3, kZR, kState, VAN_ST_MON_SIZE);
    const Asm::Sec back = a.section();
    a.cold();
    a.bind(fail);
    if (hs == kNoReg) {
        a.movz(true, kS30, 1, 0);
        a.str_u(3, kS30, kState, state_off(rs));
    } else if (hs != 31) {
        a.movz(true, R(hs), 1, 0);
    }
    a.str_u(3, kZR, kState, VAN_ST_MON_SIZE);
    a.b(done);
    a.set_section(back);
    a.bind(done);
}

void lower_lse(Gen& g, const Insn& i) {
    Asm& a = g.a;
    const uint32_t w = i.w, size = bits(w, 31, 30), bytes = 1u << size;
    const uint32_t rt = bits(w, 4, 0), rn = bits(w, 9, 5), rs = bits(w, 20, 16);
    const bool cas = emitter_is(i.f, emit_cas);
    const Label start = a.label();
    if (rn == 31) sp_check(g);
    a.bind(start);
    addr_imm(g, rn, 0);
    align(g, bytes);
    probe(g, start, bytes, true, 0x200u, nullptr, memo_slot(g, rn));  // read and write
    a.add_reg(true, kS16, kS16, kS17);
    auto hostreg = [&](uint32_t r) { return r == 31 ? 31u : g.hreg(r); };
    const uint32_t hs = hostreg(rs), ht = hostreg(rt);
    const Reg vs = hs == kNoReg ? kS17 : hs == 31 ? kZR : R(hs);
    const Reg vt = ht == kNoReg ? kS30 : ht == 31 ? kZR : R(ht);
    if (hs == kNoReg) a.ldr_u(3, kS17, kState, state_off(rs));
    if (cas && ht == kNoReg) a.ldr_u(3, kS30, kState, state_off(rt));
    a.renamed(w, {{16, vs}, {5, kS16}, {0, vt}});
    if (cas) {
        if (hs == kNoReg) a.str_u(3, kS17, kState, state_off(rs));
    } else {
        if (ht == kNoReg) a.str_u(3, kS30, kState, state_off(rt));
    }
}

}  // namespace van::cg
