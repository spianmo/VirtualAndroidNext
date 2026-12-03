// SPDX-License-Identifier: GPL-2.0-or-later
//
// Branches (abi.md §9-§11, §19.4-§19.8): direct branches inside the unit are
// host branches (a poll before every backward one); to another page they
// take a link slot of the binding; to an uncovered word an exit. BL pushes
// the region return ring {guest return pc, host return, binding} and calls
// with a host bl/blr, so RET pairs with a host ret; BR/BLR try the site's
// inline cache, then the native target table, then the resolver, then the
// gadget path (X5). Every call, return, indirect branch and link polls first.
#include "gen.h"

namespace van::cg {

namespace {

constexpr uint32_t rh(uint32_t k) { return VAN_RGN_VC_RH + 8 * k; }

Reg guest_x30(const Gen& g) { return g.pinned() ? R(g.hreg(30)) : kS30; }
bool long_tb(const Gen& g) { return g.flags & Gen::kLongTb; }

// Target label for a branch at the current word to t: an intra-unit entry,
// or a stub that leaves (a link with its poll, or an exit).
Label target_label(Gen& g, int32_t t) {
    if (t >= 0 && t < 4096 && g.in[t / 4].covered) return g.entry[t / 4];
    const Label l = g.a.label();
    ColdScope c(g.a);
    g.a.bind(l);
    g.goto_target(t, false);
    return l;
}

// Backward: the target word is at or before the branch's own.
bool backward(const Gen& g, int32_t t) {
    return t >= 0 && t < 4096 && t <= g.off_of(g.cur) && g.in[t / 4].covered;
}

// Guest x30 = page_va + 4 * r (the return address of a call at r - 1).
void set_return(Gen& g, Reg dst, uint32_t r) {
    g.page_va(dst);
    if (r * 4 >= 4096) g.a.add_imm(true, dst, dst, (r * 4) >> 12, true);
    if ((r * 4) & 0xfff) g.a.add_imm(true, dst, dst, (r * 4) & 0xfff);
}

// The region ring push of a call whose return is word r (abi.md §19.5), with
// x16 left alone (BLR: it holds the target). Sets guest x30. ret is bound by
// the caller right after its bl/blr.
void ring_push(Gen& g, uint32_t r, Label ret) {
    Asm& a = g.a;
    a.ldr_u(3, kS17, kVcpu, VAN_RGN_VC_RR_TOP);
    a.add_imm(true, kS30, kS17, VAN_RGN_RR_SIZE);
    a.bfxil(kS17, kS30, 0, VAN_RGN_RR_WRAP_BITS);  // the next slot, inside the 1 KiB ring
    set_return(g, kS30, r);
    a.str_u(3, kS30, kS17, VAN_RGN_RR_PC);
    if (g.pinned()) a.mov(guest_x30(g), kS30);
    else a.str_u(3, kS30, kState, state_off(30));
    a.adr(kS30, ret);
    a.str_u(3, kS30, kS17, VAN_RGN_RR_HOST);
    a.str_u(3, kBinding, kS17, VAN_RGN_RR_BINDING);
    a.str_u(3, kS17, kVcpu, VAN_RGN_VC_RR_TOP);
}

// x16 = BranchAddr target: the native target table, then the resolver
// (IC slot j or none), then X5. `call`: continue at `site` (the blr) on a hit.
// With an IC slot (a BR/BLR site's IC missed: x30 = the slot's pc ^ x16) an
// empty slot asks the resolver first, which fills it: a target already in
// the table would otherwise never fill the site's IC.
void table_lookup(Gen& g, uint32_t ic, Label site, bool call) {
    Asm& a = g.a;
    const Label res = a.label();
    if (ic != UINT32_MAX) {
        a.eor_reg(true, kS30, kS30, kS16);  // the slot's pc
        a.add_imm(true, kS30, kS30, 4);
        static_assert(VAN_RGN_NO_PC + 4 == (1ull << 56), "the empty slot's pc");
        a.eor_imm(true, kS30, kS30, 1ull << 56);
        a.cbz(true, kS30, res);
    }
    a.eor_reg(true, kS17, kS16, kS16, LSR, VAN_RGN_NT_SHIFT);
    a.ubfx(kS17, kS17, 2, VAN_RGN_NT_BITS);
    a.ldr_u(3, kS30, kVcpu, VAN_RGN_VC_NTAB);
    a.add_reg(true, kS17, kS30, kS17, LSL, 4);
    a.ldp(true, kS30, kS17, kS17, 0);
    a.eor_reg(true, kS30, kS30, kS16);
    a.cbnz(true, kS30, res);
    a.ldp(true, kS16, kBinding, kS17, 0);
    if (call) a.b(site);
    else a.br(kS16);
    a.bind(res);
    if (ic != UINT32_MAX) a.add_any(kS17, kBinding, int64_t(g.ic_off(ic)), kS30);
    else a.movz(true, kS17, 0, 0);
    a.ldr_u(3, kS30, kVcpu, rh(VAN_RGN_RH_RESOLVE));
    a.blr(kS30);
    const Label x5 = a.label();
    a.cbz(true, kS17, x5);
    a.ldp(true, kS16, kBinding, kS17, 0);
    if (call) a.b(site);
    else a.br(kS16);
    a.bind(x5);
    a.ldr_u(3, kS30, kVcpu, rh(VAN_RGN_RH_INDIRECT));
    a.br(kS30);
}

}  // namespace

bool classify_branch(Insn& i, uint32_t word) {
    const uint32_t w = i.w;
    const int32_t here = int32_t(word * 4);
    if (emitter_is(i.f, emit_bcond)) {
        i.cls = Cls::kBranch;
        i.target = here + int32_t(sext(bits(w, 23, 5), 19) * 4);
        i.flow = (w & 0xf) >= 14 ? Flow::kJump : Flow::kCond;
        return true;
    }
    if (emitter_is(i.f, emit_b_imm)) {
        i.cls = Cls::kBranch;
        i.target = here + int32_t(sext(w & 0x3ffffff, 26) * 4);
        i.flow = (w >> 31) ? Flow::kCall : Flow::kJump;
        return true;
    }
    if (emitter_is(i.f, emit_cb)) {
        i.cls = Cls::kBranch;
        i.target = here + int32_t(sext(bits(w, 23, 5), 19) * 4);
        i.flow = Flow::kCond;
        return true;
    }
    if (emitter_is(i.f, emit_tb)) {
        i.cls = Cls::kBranch;
        i.target = here + int32_t(sext(bits(w, 18, 5), 14) * 4);
        i.flow = Flow::kCond;
        return true;
    }
    if (emitter_is(i.f, emit_br)) {
        i.cls = Cls::kInd;
        i.flow = bits(w, 24, 21) == 1 ? Flow::kCallInd : Flow::kInd;
        return true;
    }
    return false;
}

void lower_branch(Gen& g, const Insn& i) {
    Asm& a = g.a;
    const uint32_t w = i.w;
    const int32_t t = i.target;
    if (emitter_is(i.f, emit_b_imm) && (w >> 31)) {  // BL
        const bool in_page = t >= 0 && t < 4096;
        if (in_page && !g.in[t / 4].covered) {
            // the callee runs on gadgets: x30 and an exit (no ring entry)
            if (g.pinned()) set_return(g, guest_x30(g), g.cur + 1);
            else {
                set_return(g, kS30, g.cur + 1);
                a.str_u(3, kS30, kState, state_off(30));
            }
            a.b(g.exit_to(t, VAN_UNIT_EXIT_STEP));
            return;
        }
        g.emit_poll(g.cur);
        const Label ret = a.label();
        ring_push(g, g.cur + 1, ret);
        if (in_page) {
            a.bl(g.entry[t / 4]);
        } else {
            a.add_any(kS17, kBinding, int64_t(g.link_off(g.link_index(t))), kS16);
            a.ldp(true, kS16, kBinding, kS17, 0);
            a.blr(kS16);
        }
        a.bind(ret);  // the next word starts a block: its V registers are loaded from the state on demand
        return;
    }
    if (i.flow == Flow::kJump) {  // B, B.al, B.nv
        g.goto_target(t, backward(g, t));
        return;
    }
    // conditional
    if (backward(g, t)) g.emit_poll(g.cur);
    const Label l = target_label(g, t);
    if (emitter_is(i.f, emit_bcond)) {
        a.bcond(Cond(w & 0xf), l);
        return;
    }
    Scratch s = scratch_for(g, false);
    const Reg rt = rd_src(g, bits(w, 4, 0), false, s);
    if (emitter_is(i.f, emit_cb)) {
        const bool sf = w >> 31, nz = bits(w, 24, 24);
        if (nz) a.cbnz(sf, rt, l);
        else a.cbz(sf, rt, l);
        return;
    }
    const uint32_t bit = (bits(w, 31, 31) << 5) | bits(w, 23, 19);
    const bool nz = bits(w, 24, 24);
    if (long_tb(g)) {
        const Label skip = a.label();
        if (nz) a.tbz(rt, bit, skip);
        else a.tbnz(rt, bit, skip);
        a.b(l);
        a.bind(skip);
        return;
    }
    if (nz) a.tbnz(rt, bit, l);
    else a.tbz(rt, bit, l);
}

void lower_ind(Gen& g, const Insn& i) {
    Asm& a = g.a;
    const uint32_t opc = bits(i.w, 24, 21), rn = bits(i.w, 9, 5);
    g.emit_poll(g.cur);
    const uint32_t hn = rn == 31 ? kNoReg : g.hreg(rn);
    if (opc == 2) {  // RET Xn
        Reg v = kS16;
        if (rn == 31) a.movz(true, kS16, 0, 0);
        else if (hn != kNoReg) v = R(hn);
        else a.ldr_u(3, kS16, kState, state_off(rn));
        a.ldr_u(3, kS17, kVcpu, VAN_RGN_VC_RR_TOP);
        a.ldr_u(3, kS30, kS17, VAN_RGN_RR_PC);
        a.eor_reg(true, kS30, kS30, v);
        const Label miss = a.label();
        a.cbnz(true, kS30, miss);
        a.ldp(true, kS30, kBinding, kS17, VAN_RGN_RR_HOST);
        a.sub_imm(true, kS16, kS17, VAN_RGN_RR_SIZE);
        a.bfxil(kS17, kS16, 0, VAN_RGN_RR_WRAP_BITS);
        a.str_u(3, kS17, kVcpu, VAN_RGN_VC_RR_TOP);
        a.ret(kS30);
        // miss: pop anyway, then the table with BranchAddr(Xn)
        const Asm::Sec back = a.section();
        a.cold();
        a.bind(miss);
        a.sub_imm(true, kS30, kS17, VAN_RGN_RR_SIZE);
        a.bfxil(kS17, kS30, 0, VAN_RGN_RR_WRAP_BITS);
        a.str_u(3, kS17, kVcpu, VAN_RGN_VC_RR_TOP);
        a.sbfx(kS16, v, 0, 56);
        table_lookup(g, UINT32_MAX, Label{}, false);
        a.set_section(back);
        return;
    }
    // BR / BLR: the target first (BLR reads Rn before it writes x30)
    if (rn == 31) a.movz(true, kS16, 0, 0);
    else if (hn != kNoReg) a.sbfx(kS16, R(hn), 0, 56);
    else {
        a.ldr_u(3, kS16, kState, state_off(rn));
    }
    if (rn != 31 && hn == kNoReg) a.sbfx(kS16, kS16, 0, 56);
    const uint32_t ic = g.ic_index(g.cur);
    const bool call = opc == 1;
    const Label ret = a.label(), site = a.label(), nt = a.label();
    if (call) ring_push(g, g.cur + 1, ret);
    a.add_any(kS17, kBinding, int64_t(g.ic_off(ic)), kS30);
    a.ldp(true, kS30, kS17, kS17, 0);
    a.eor_reg(true, kS30, kS30, kS16);
    a.cbnz(true, kS30, nt);
    a.ldp(true, kS16, kBinding, kS17, 0);
    a.bind(site);
    if (call) {
        a.blr(kS16);
        a.bind(ret);  // the next word starts a block (see above)
    } else {
        a.br(kS16);
    }
    const Asm::Sec back = a.section();
    a.cold();
    a.bind(nt);
    table_lookup(g, ic, site, call);
    a.set_section(back);
}

}  // namespace van::cg
