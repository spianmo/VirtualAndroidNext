// SPDX-License-Identifier: GPL-2.0-or-later
//
// System instructions (abi.md §15): TPIDR_EL0/TPIDRRO_EL0 in van_cpu_state,
// NZCV, FPSR, CNTVCT/CNTFRQ as host system registers, FPCR read from the
// state copy and written masked to the state and the host (as the gadgets);
// hints and prefetches are nothing; DMB/DSB the same host instruction; ISB
// the host ISB and then a poll; CLREX opens the monitor; DC ZVA zeroes the
// 64-byte block through the write TLB, DC CVAC/CVAU/CIVAC probe their address
// as a read; SVC leaves through X4 to van_leave. MRS of CTR, DCZID and the ID
// space, IC IVAU, BRK, HLT and UDF stay on gadgets.
#include "gen.h"

namespace van::cg {

namespace {

constexpr uint32_t rh(uint32_t k) { return VAN_RGN_VC_RH + 8 * k; }

enum SysKind : uint8_t {
    kHint, kClrex, kBarrier, kIsb, kDcZva, kDcVa, kSvc,
    kMrsTpidr, kMrsTpidrro, kMrsNzcv, kMrsFpcr, kMrsFpsr, kMrsCntvct, kMrsCntvctss, kMrsCntfrq,
    kMsrTpidr, kMsrNzcv, kMsrFpcr, kMsrFpsr, kNoSys
};

SysKind kind_of(const Insn& i) {
    const FormDesc* f = i.f;
    if (emitter_is(f, emit_hint)) return kHint;
    if (emitter_is(f, emit_clrex)) return kClrex;
    if (emitter_is(f, emit_dsb) || emitter_is(f, emit_dmb)) return kBarrier;
    if (emitter_is(f, emit_isb)) return kIsb;
    if (emitter_is(f, emit_sys_dc)) return bits(i.w, 11, 8) == 0x4 ? kDcZva : kDcVa;
    if (emitter_is(f, emit_svc)) return kSvc;
    switch (form_id(f)) {
    case F_MRS_TPIDR_EL0: return kMrsTpidr;
    case F_MRS_TPIDRRO_EL0: return kMrsTpidrro;
    case F_MRS_NZCV: return kMrsNzcv;
    case F_MRS_FPCR: return kMrsFpcr;
    case F_MRS_FPSR: return kMrsFpsr;
    case F_MRS_CNTVCT_EL0: return kMrsCntvct;
    case F_MRS_CNTVCTSS_EL0: return kMrsCntvctss;
    case F_MRS_CNTFRQ_EL0: return kMrsCntfrq;
    case F_MSR_TPIDR_EL0: return kMsrTpidr;
    case F_MSR_NZCV: return kMsrNzcv;
    case F_MSR_FPCR: return kMsrFpcr;
    case F_MSR_FPSR: return kMsrFpsr;
    default: return kNoSys;
    }
}

}  // namespace

bool classify_sys(Insn& i) {
    const SysKind k = kind_of(i);
    if (k == kNoSys) return false;
    i.cls = Cls::kSys;
    if (k == kIsb) i.flow = Flow::kIsb;
    if (k == kSvc) i.flow = Flow::kSvc;
    return true;
}

void lower_sys(Gen& g, const Insn& i) {
    Asm& a = g.a;
    const uint32_t rt = bits(i.w, 4, 0);
    Scratch s = scratch_for(g, false);
    switch (kind_of(i)) {
    case kHint: return;
    case kClrex:
        a.str_u(3, kZR, kState, VAN_ST_MON_SIZE);
        a.word(0xD503305Fu);  // clrex
        return;
    case kBarrier: a.word(i.w); return;  // DMB/DSB: no register fields
    case kIsb:
        a.isb();
        g.emit_poll(g.cur + 1);  // after the ISB (abi.md §13, §16)
        return;
    case kSvc: {
        const uint64_t raw = (uint64_t(VAN_EXIT_SYSCALL) << 40) | i.w;
        a.mov_imm(kS16, raw);
        a.movz(false, kS17, g.cur, 0);
        a.ldr_u(3, kS30, kVcpu, rh(VAN_RGN_RH_INSN));
        a.br(kS30);
        return;
    }
    case kDcZva: {
        const Label start = a.label();
        a.bind(start);
        const Reg v = rd_src(g, rt, false, s);
        a.and_imm(true, kS16, v, 0x00ffffffffffffc0ull);
        probe(g, start, 64, true, 0, nullptr, rt == 31 ? kNoMemo : memo_slot(g, rt));
        a.add_reg(true, kS16, kS16, kS17);
        for (int32_t o = 0; o < 64; o += 16) a.stp(true, kZR, kZR, kS16, o);
        return;
    }
    case kDcVa: {
        const Label start = a.label();
        a.bind(start);
        const Reg v = rd_src(g, rt, false, s);
        a.and_imm(true, kS16, v, 0x00ffffffffffffffull);
        probe(g, start, 1, false, 0, nullptr, rt == 31 ? kNoMemo : memo_slot(g, rt));
        return;
    }
    case kMrsTpidr:
    case kMrsTpidrro: {
        Dst d = rd_dst(g, rt, false, s);
        if (d.h == kZR) return;
        a.ldr_u(3, d.h, kState, kind_of(i) == kMrsTpidr ? VAN_ST_TPIDR : VAN_ST_TPIDRRO);
        commit(g, d);
        return;
    }
    case kMrsFpcr: {
        Dst d = rd_dst(g, rt, false, s);
        if (d.h == kZR) return;
        a.ldr_u(2, d.h, kState, VAN_ST_FPCR);
        commit(g, d);
        return;
    }
    case kMrsNzcv:
    case kMrsFpsr:
    case kMrsCntvct:
    case kMrsCntvctss:
    case kMrsCntfrq: {
        const SysKind k = kind_of(i);
        if (k == kMrsCntvctss) a.isb();
        Dst d = rd_dst(g, rt, false, s);
        if (d.h == kZR) d.h = kS16;  // the read still happens (counters are not side effects)
        a.mrs(d.h, k == kMrsNzcv ? kSysNzcv : k == kMrsFpsr ? kSysFpsr : k == kMrsCntfrq ? kSysCntfrq : kSysCntvct);
        commit(g, d);
        return;
    }
    case kMsrTpidr: {
        const Reg v = rd_src(g, rt, false, s);
        a.str_u(3, v, kState, VAN_ST_TPIDR);
        return;
    }
    case kMsrNzcv: {
        const Reg v = rd_src(g, rt, false, s);
        a.msr(kSysNzcv, v);
        return;
    }
    case kMsrFpcr: {
        const Reg v = rd_src(g, rt, false, s);
        a.movz(false, kS17, VAN_PROFILE_FPCR_WRITABLE >> 16, 1);
        a.and_reg(false, kS16, v, kS17);
        a.str_u(2, kS16, kState, VAN_ST_FPCR);
        a.msr(kSysFpcr, kS16);
        return;
    }
    case kMsrFpsr: {
        const Reg v = rd_src(g, rt, false, s);
        a.movz(false, kS17, VAN_PROFILE_FPSR_WRITABLE >> 16, 1);
        a.movk(false, kS17, VAN_PROFILE_FPSR_WRITABLE & 0xffff, 0);
        a.and_reg(false, kS16, v, kS17);
        a.msr(kSysFpsr, kS16);
        return;
    }
    case kNoSys: std::abort();
    }
}

}  // namespace van::cg
