// SPDX-License-Identifier: GPL-2.0-or-later
//
// Integer loads and stores (abi.md §14, §19.1-§19.2, §20 v2). The address
// goes to x16 and is untagged (TBI); the page memo slot of where the base
// points (plan_memo), when this run wrote it on every path here, accepts it
// when the access lies in the slot's page; else a probe of the read or write
// TLB accepts it when the entry at the first byte's page is tagged with the
// last byte's page (one compare, no flags; a page-crossing access never hits)
// and copies the entry to the slot; the access is the host instruction of
// the same kind at [x16, x17] (x17 the addend). SP-based accesses use SP's
// slot (the SP window without the memo) and check SP's alignment once per
// path. A TLB miss calls RH_FILL and retries, or leaves through X2 at the
// instruction with nothing done: probes precede every effect, including
// base writeback, so the gadget path's fault is precise. Encodings the
// architecture leaves UNPREDICTABLE (writeback into the transfer register,
// LDP to one register) stay on gadgets.
#include <algorithm>

#include "gen.h"

namespace van::cg {

namespace {

constexpr uint32_t rh(uint32_t k) { return VAN_RGN_VC_RH + 8 * k; }
constexpr uint64_t kUntag = 0x00ffffffffffffffull;

uint32_t fill_desc(uint32_t size, bool write, uint32_t extra) {
    return (size - 1) | (write ? 0x100u : 0) | extra;
}

// index into the engine's load/store kinds; -1 unallocated, -2 PRFM
int ldst_kind(uint32_t size, uint32_t opc) {
    if (size < 2) return int(size * 4 + opc);
    if (size == 2) return opc < 3 ? int(8 + opc) : -1;
    if (opc < 2) return int(11 + opc);
    return opc == 2 ? -2 : -1;
}
bool kind_store(int k) { return k == 0 || k == 4 || k == 8 || k == 11; }

enum class Mode : uint8_t { kOff, kPre, kPost, kReg, kLit };

// A decoded single-register or pair access.
struct Acc {
    bool pair = false, store = false, ordered = false, prefetch = false;
    uint32_t size = 0;    // log2 of one register's bytes
    uint32_t rt = 0, rt2 = 0, rn = 0, rm = 0;
    Mode mode = Mode::kOff;
    int64_t off = 0;      // immediate (bytes)
    uint32_t ext = 0, amt = 0;  // register offset: option, shift amount
    uint32_t host = 0;    // host instruction word without its register fields
};

bool decode_acc(const Insn& i, Acc* a) {
    const uint32_t w = i.w;
    const FormDesc* f = i.f;
    a->rt = bits(w, 4, 0);
    a->rn = bits(w, 9, 5);
    if (emitter_is(f, emit_ldst_uimm) || emitter_is(f, emit_ldst_imm9) || emitter_is(f, emit_ldst_reg)) {
        const uint32_t size = bits(w, 31, 30), opc = bits(w, 23, 22);
        const int k = ldst_kind(size, opc);
        if (k == -1) return false;
        if (emitter_is(f, emit_ldst_uimm)) {
            a->mode = Mode::kOff;
            a->off = int64_t(bits(w, 21, 10)) << size;
        } else if (emitter_is(f, emit_ldst_imm9)) {
            const uint32_t m = bits(w, 11, 10);
            if (k == -2 && m != 0) return false;  // only PRFUM
            a->mode = m == 1 ? Mode::kPost : m == 3 ? Mode::kPre : Mode::kOff;
            a->off = sext(bits(w, 20, 12), 9);
        } else {
            const uint32_t option = bits(w, 15, 13);
            if (!(option & 2)) return false;
            a->mode = Mode::kReg;
            a->rm = bits(w, 20, 16);
            a->ext = option;
            a->amt = bits(w, 12, 12) ? size : 0;
        }
        if (k == -2) {
            a->prefetch = true;
            return true;
        }
        a->size = size;
        a->store = kind_store(k);
        a->host = 0x38206800u | (size << 30) | (opc << 22);  // LDR/STR (register), LSL #0
        return true;
    }
    if (emitter_is(f, emit_ld_lit)) {
        const uint32_t opc = bits(w, 31, 30);
        if (opc == 3) {
            a->prefetch = true;
            return true;
        }
        a->mode = Mode::kLit;
        a->off = sext(bits(w, 23, 5), 19) * 4;
        a->size = opc == 1 ? 3 : 2;
        a->host = opc == 0 ? (0x38206800u | (2u << 30) | (1u << 22))
                  : opc == 1 ? (0x38206800u | (3u << 30) | (1u << 22))
                             : (0x38206800u | (2u << 30) | (2u << 22));  // LDRSW
        return true;
    }
    if (emitter_is(f, emit_ldst_pair)) {
        const uint32_t opc = bits(w, 31, 30), cls = bits(w, 25, 23), l = bits(w, 22, 22);
        if (opc == 3 || (opc == 1 && !l)) return false;
        a->pair = true;
        a->store = !l;
        a->rt2 = bits(w, 14, 10);
        a->size = opc == 2 ? 3 : 2;
        a->off = sext(bits(w, 21, 15), 7) * (int64_t(1) << a->size);
        a->mode = cls == 1 ? Mode::kPost : cls == 3 ? Mode::kPre : Mode::kOff;
        a->host = (w & 0xC0400000u) | 0x29000000u;  // LDP/STP/LDPSW (signed offset 0)
        return true;
    }
    if (emitter_is(f, emit_ordered)) {
        const uint32_t size = bits(w, 31, 30);
        a->ordered = true;
        a->size = size;
        a->mode = Mode::kOff;
        if (bits(w, 29, 24) == 0x38) {  // LDAPR
            a->host = 0x38BFC000u | (size << 30);
        } else {
            a->store = !bits(w, 22, 22);
            a->host = (a->store ? 0x089FFC00u : 0x08DFFC00u) | (size << 30);
        }
        return true;
    }
    if (emitter_is(f, emit_ordered_off)) {
        const uint32_t size = bits(w, 31, 30), opc = bits(w, 23, 22);
        const int k = ldst_kind(size, opc);
        if (k < 0) return false;
        a->ordered = true;
        a->size = size;
        a->store = kind_store(k);
        a->mode = Mode::kOff;
        a->off = sext(bits(w, 20, 12), 9);
        a->host = w & 0xFFE00000u;  // LDAPUR*/STLUR with imm9 = 0
        return true;
    }
    return false;
}

bool writeback(const Acc& a) { return a.mode == Mode::kPre || a.mode == Mode::kPost; }

// rd = guest register r's value for an address (31 = SP).
Reg base_reg(Gen& g, uint32_t r, Reg tmp) {
    const uint32_t h = g.hreg(r);
    if (h != kNoReg) return R(h);
    g.a.ldr_u(3, tmp, kState, state_off(r));
    return tmp;
}

}  // namespace

void sp_test(Gen& g) {
    const Label step = g.step(g.cur);
    const Reg sp = base_reg(g, 31, kS16);
    g.a.and_imm(true, kS16, sp, 15);
    g.a.cbnz(true, kS16, step);
}

void sp_check(Gen& g) {
    if (g.sp_ok) return;
    sp_test(g);
    g.sp_ok = true;
}

void addr_imm(Gen& g, uint32_t base, int64_t off) {
    const Reg b = base_reg(g, base, kS16);
    if (off) {
        g.a.add_any(kS16, b, off, kS17);
        g.a.and_imm(true, kS16, kS16, kUntag);
    } else {
        g.a.and_imm(true, kS16, b, kUntag);
    }
}

uint32_t memo_slot(const Gen& g, uint32_t r) {
    if (g.flags & VAN_CODEGEN_F_NO_MEMO) return kNoMemo;
    if (r == 31) return VAN_RGN_TLB_MEMO_SP;
    if (g.prov.empty()) return r;
    const uint8_t p = g.prov[g.cur][r];
    return p < 32 ? p : r;
}

bool memo_warm(const Gen& g, uint32_t slot, bool write) {
    if (slot == kNoMemo) return false;
    // SP's slot holds the stack's page from the caller's accesses (as the
    // SP window of v1 did)
    if (slot == VAN_RGN_TLB_MEMO_SP || (g.flags & VAN_CODEGEN_F_MEMO_ALL) || g.warm.empty()) return true;
    return (g.warm[g.cur] >> (slot + (write ? 32 : 0))) & 1;
}

namespace {

// Whether a cold probe copies its TLB entry to slot: some access of the unit
// checks the slot warm.
bool memo_copy(const Gen& g, uint32_t slot, bool write) {
    if (slot == kNoMemo) return false;
    if (g.warm.empty()) return true;
    return (g.memo_used >> (slot + (write ? 32 : 0))) & 1;
}

}  // namespace

namespace {

// x30 = 0 when the TLB entry of x16's page holds the page of the access's
// last byte; x17 = its addend. With a memo slot the entry is copied to the
// slot before the compare, whether it matches or not (abi.md §20: a slot
// holds only what its TLB held).
void tlb_lookup(Gen& g, uint32_t size, bool write, uint32_t slot = kNoMemo) {
    Asm& a = g.a;
    const Reg tlb = write ? kWtlb : kRtlb;
    a.ubfx(kS17, kS16, 12, VAN_TLB_BITS);
    a.add_reg(true, kS17, tlb, kS17, LSL, 4);
    a.ldp(true, kS30, kS17, kS17, 0);
    if (slot != kNoMemo) a.stp(true, kS30, kS17, tlb, VAN_RGN_TLB_MEMO(int32_t(slot)));
    a.sub_reg(true, kS30, kS16, kS30);
    if (size > 1) a.add_imm(true, kS30, kS30, size - 1);
    a.lsr(kS30, kS30, 12);
}

// RH_FILL for the access; then the probe again (start), or fail.
void fill_call(Gen& g, Label start, uint32_t size, bool write, uint32_t extra, Label fail) {
    Asm& a = g.a;
    a.movz(true, kS17, fill_desc(size, write, extra), 0);
    a.ldr_u(3, kS30, kVcpu, rh(VAN_RGN_RH_FILL));
    a.blr(kS30);
    v_reload(g);  // the helper may clobber host V registers
    a.cbz(true, kS16, start);
    a.b(fail);
}

}  // namespace

void probe(Gen& g, Label start, uint32_t size, bool write, uint32_t extra, const Label* refuse, uint32_t slot) {
    Asm& a = g.a;
    const Label fail = refuse ? *refuse : g.step(g.cur);  // made before the cold code below
    if (!memo_warm(g, slot, write)) {
        // No slot, or one this run has not written on every path to here
        // (it likely holds another object's page, and a slot miss is a
        // mispredicted branch): the TLB probe inline, and with a slot the
        // entry it read is copied there for the accesses after it.
        tlb_lookup(g, size, write, memo_copy(g, slot, write) ? slot : kNoMemo);
        const Label miss = a.label();
        a.cbnz(true, kS30, miss);
        ColdScope c(a);
        a.bind(miss);
        fill_call(g, start, size, write, extra, fail);
        return;
    }
    // The page memo (abi.md §20, v2): slot = {untagged page, addend} of the
    // page this base register reached last; the access hits when its first
    // and last byte lie in that page: ((va ^ page) + size - 1) >> 12 == 0
    // (va is untagged, so the sum never wraps; the invalid page 1 << 63
    // fails it). The slot's load does not depend on the address.
    const Reg tlb = write ? kWtlb : kRtlb;
    a.ldp(true, kS30, kS17, tlb, VAN_RGN_TLB_MEMO(int32_t(slot)));
    a.eor_reg(true, kS30, kS16, kS30);
    if (size > 1) a.add_imm(true, kS30, kS30, size - 1);
    a.lsr(kS30, kS30, 12);
    const Label miss = a.label(), hit = a.label();
    a.cbnz(true, kS30, miss);
    a.bind(hit);
    ColdScope c(a);
    a.bind(miss);
    tlb_lookup(g, size, write, slot);
    const Label fill = a.label();
    a.cbnz(true, kS30, fill);
    a.b(hit);
    a.bind(fill);
    fill_call(g, start, size, write, extra, fail);
}

namespace {

// The SP window probe of x16 (abi.md §19.2); a window miss asks RH_SPW, and
// when that cannot cover it the normal probe runs out of line (recompute:
// emits the address again) and continues at `access`.
template <typename Recompute>
void spw_probe(Gen& g, Label start, Label access, uint32_t size, bool write, Recompute recompute,
               const Label* refuse = nullptr) {
    Asm& a = g.a;
    // The window has no index, so unlike a TLB probe the check must also
    // reject an access that starts below the window's page and ends in it
    // (va - window negative): tbnz on the sign before the last byte's check.
    const Label miss = a.label();
    a.ldp(true, kS30, kS17, kVcpu, VAN_RGN_VC_SPW_VA);
    a.sub_reg(true, kS30, kS16, kS30);
    if (g.flags & Gen::kLongTb) {  // a unit too large for TBNZ's range to the cold stubs
        const Label ok = a.label();
        a.tbz(kS30, 63, ok);
        a.b(miss);
        a.bind(ok);
    } else {
        a.tbnz(kS30, 63, miss);
    }
    if (size > 1) a.add_imm(true, kS30, kS30, size - 1);
    a.lsr(kS30, kS30, 12);
    a.cbnz(true, kS30, miss);
    ColdScope c(a);
    a.bind(miss);
    a.movz(true, kS17, fill_desc(size, write, 0), 0);
    a.ldr_u(3, kS30, kVcpu, rh(VAN_RGN_RH_SPW));
    a.blr(kS30);
    v_reload(g);
    a.cbz(true, kS16, start);
    const Label again = a.label();
    a.bind(again);
    recompute();
    probe(g, again, size, write, 0, refuse);
    a.b(access);
}

// x16 = untagged address of the access (no writeback yet).
void emit_address(Gen& g, const Acc& acc) {
    Asm& a = g.a;
    if (acc.mode == Mode::kLit) {
        g.pc_value(kS16, int64_t(g.cur) * 4 + acc.off, kS17);
        return;
    }
    if (acc.mode == Mode::kReg) {
        const Reg b = base_reg(g, acc.rn, kS16);
        Reg m = kZR;
        if (acc.rm != 31) {
            const uint32_t h = g.hreg(acc.rm);
            if (h != kNoReg) m = R(h);
            else {
                a.ldr_u(3, kS17, kState, state_off(acc.rm));
                m = kS17;
            }
        }
        a.add_ext(kS16, b, m, Ext(acc.ext), acc.amt);
        a.and_imm(true, kS16, kS16, kUntag);
        return;
    }
    addr_imm(g, acc.rn, acc.mode == Mode::kPost ? 0 : acc.off);
}

}  // namespace

bool classify_mem(Insn& i) {
    Acc a;
    if (!decode_acc(i, &a)) return false;
    if (!a.prefetch && writeback(a) && a.rn != 31) {
        if (a.rt == a.rn || (a.pair && a.rt2 == a.rn)) return false;  // UNPREDICTABLE
    }
    if (a.pair && !a.store && a.rt == a.rt2) return false;  // UNPREDICTABLE
    i.cls = Cls::kMem;
    return true;
}

// Whether the instruction may leave SP misaligned when it was aligned (the
// gadget translator's rule).
bool may_misalign_sp(const Insn& i) {
    const uint32_t w = i.w;
    Acc a;
    if (i.cls == Cls::kMem && decode_acc(i, &a)) {
        if (a.prefetch || !writeback(a) || a.rn != 31) return false;
        return (a.off & 15) != 0;
    }
    if (i.cls == Cls::kFpMem) return true;  // conservative (lower_fp.cc keeps it exact)
    if (i.cls != Cls::kDp || bits(w, 4, 0) != 31) return false;
    if (emitter_is(i.f, emit_addsub_imm)) {
        if (bits(w, 29, 29)) return false;  // ADDS/SUBS write XZR
        const uint64_t imm = uint64_t(bits(w, 21, 10)) << (bits(w, 22, 22) * 12);
        return !((w >> 31) && bits(w, 9, 5) == 31 && (imm & 15) == 0);
    }
    if (emitter_is(i.f, emit_logic_imm)) return bits(w, 30, 29) != 3;
    if (emitter_is(i.f, emit_addsub_ext)) return !bits(w, 29, 29);
    return false;
}

namespace {

using Prov = std::array<uint8_t, 32>;
constexpr uint8_t kTop = 0xff;  // not reached yet

// Where every register points and which memo slots this run has written.
struct MState {
    Prov p;
    uint64_t warm;  // bit s: read slot s, bit 32 + s: write slot s (written on every path here)
};
constexpr uint64_t slot_bits(uint32_t s) { return (1ull << s) | (1ull << (32 + s)); }
constexpr uint64_t kSpWarm = slot_bits(31);

// Register r holds a new pointer: it takes its own slot, which then holds
// another object's page (cold); registers that used slot r take their own,
// cold as well, and so on.
void claim(MState& m, uint32_t r) {
    if (r >= 31) return;
    uint32_t todo = 1u << r, done = 0;
    m.p[r] = uint8_t(r);
    while (todo) {
        const uint32_t q = uint32_t(__builtin_ctz(todo));
        todo &= todo - 1;
        done |= 1u << q;
        m.warm &= ~slot_bits(q);
        for (uint32_t x = 0; x < 31; ++x)
            if (x != q && m.p[x] == q) {
                m.p[x] = uint8_t(x);
                if (!(done & (1u << x))) todo |= 1u << x;
            }
    }
}

// The base register and direction of the probe an instruction makes through
// a base register (not a literal), as its lowering makes it.
bool access_of(const Gen& g, uint32_t word, uint32_t* base, bool* write) {
    const Insn& i = g.in[word];
    const uint32_t w = i.w;
    switch (i.cls) {
    case Cls::kMem: {
        Acc a;
        if (!decode_acc(i, &a) || a.prefetch || a.mode == Mode::kLit) return false;
        *base = a.mode == Mode::kReg && a.rm != 31 ? a.rm : a.rn;
        *write = a.store;
        return true;
    }
    case Cls::kFpMem:
        if (form_id(i.f) == F_LDR_v_lit) return false;
        *base = fp_slot_reg(i);
        *write = !bits(w, 22, 22);
        return true;
    case Cls::kExcl:
        if (emitter_is(i.f, emit_clrex)) return false;
        *base = bits(w, 9, 5);
        *write = !emitter_is(i.f, emit_ldxr);
        return true;
    case Cls::kLse:
        *base = bits(w, 9, 5);
        *write = true;
        return true;
    case Cls::kSys:
        if (!emitter_is(i.f, emit_sys_dc) || bits(w, 4, 0) == 31) return false;
        *base = bits(w, 4, 0);
        *write = bits(w, 11, 8) == 0x4;  // DC ZVA
        return true;
    default: return false;
    }
}

// One instruction: its probe writes its slot; then the registers it writes
// point where their source did (ADD/SUB, logical immediates, MOV: the same
// slot) or somewhere new (their own slot, cold).
void transfer_memo(const Gen& g, uint32_t word, MState& m) {
    const Insn& i = g.in[word];
    const uint32_t w = i.w;
    uint32_t base;
    bool write;
    if (access_of(g, word, &base, &write)) {
        const uint32_t s = base == 31 ? 31 : (m.p[base] < 32 ? m.p[base] : base);
        m.warm |= 1ull << (s + (write ? 32 : 0));
    }
    switch (i.cls) {
    case Cls::kDp: {
        DpRegs d;
        if (!dp_regs(g, i, &d)) break;
        const uint8_t from = d.from >= 0 ? m.p[uint32_t(d.from)] : kTop;
        for (uint32_t r = 0; r < 31; ++r) {
            if (!(d.write & (1u << r)) || (d.from >= 0 && uint32_t(d.from) == r)) continue;
            if (d.from >= 0) m.p[r] = from;  // the users of r's own slot keep it
            else claim(m, r);
        }
        break;
    }
    case Cls::kAdr:
        claim(m, bits(w, 4, 0));
        break;
    case Cls::kMem: {
        Acc a;
        if (!decode_acc(i, &a) || a.prefetch || a.store) break;
        claim(m, a.rt);
        if (a.pair) claim(m, a.rt2);
        break;
    }
    case Cls::kExcl:
        if (emitter_is(i.f, emit_ldxr)) claim(m, bits(w, 4, 0));
        else if (!emitter_is(i.f, emit_clrex)) claim(m, bits(w, 20, 16));
        break;
    case Cls::kLse:
        claim(m, bits(w, 4, 0));
        if (emitter_is(i.f, emit_cas)) claim(m, bits(w, 20, 16));
        break;
    case Cls::kSys:
        if ((w >> 20) == 0xD53) claim(m, bits(w, 4, 0));  // MRS
        break;
    case Cls::kFp:
    case Cls::kFpMem:
        if (const int fi = kFpInfoOf(form_id(i.f)); fi >= 0)
            for (const FpRole& r : kFpInfo[fi].roles)
                if (r.width && r.kind == 3) claim(m, (w >> r.lsb) & 31);
        break;
    case Cls::kBranch:
        if (i.flow == Flow::kCall) claim(m, 30);
        break;
    case Cls::kInd:
        if (i.flow == Flow::kCallInd) claim(m, 30);
        break;
    case Cls::kNone: break;
    }
}

}  // namespace

// Forward over the unit's basic blocks (Gen::prov, Gen::warm), a must
// analysis: a block no block of the unit reaches (and one of each cycle no
// such block reaches, in word order: entered from outside) and a call's
// target start with every register pointing where its own slot does and no
// slot written; a call's return point keeps the callee-saved registers and
// SP's slot only (the callee may write any other), an SVC's next word no
// slot. Where origins meet a register takes its own slot, cold. A slot is
// warm where every edge in writes it; then a loop's head (a block reached by
// a backward branch) takes what its backward edges write, so the iterations
// after the first find the page the iteration before used. Only speed
// depends on it: every slot is checked, a warm one first, a cold one after
// the TLB probe.
void plan_memo(Gen& g) {
    if (g.flags & (VAN_CODEGEN_F_NO_MEMO | VAN_CODEGEN_F_NO_PROV)) return;
    MState top;
    top.p.fill(kTop);
    top.warm = ~0ull;
    MState own;
    for (uint32_t r = 0; r < 32; ++r) own.p[r] = uint8_t(r);
    own.warm = 0;
    std::vector<MState> in(kWords, top);
    std::vector<uint8_t> preds(kWords, 0), has_back(kWords, 0), reached(kWords, 0), seed(kWords, 0);
    struct Edge {
        uint32_t to;
        uint8_t kind;  // 0 plain, 1 after a call, 2 after an SVC, 3 a call's target
    };
    auto succ = [&](uint32_t last, std::vector<Edge>& out) {
        out.clear();
        const Insn& i = g.in[last];
        const bool next = last + 1 < kWords && g.in[last + 1].covered;
        const int32_t t = i.target;
        const bool tgt = t >= 0 && t < 4096 && !(t & 3) && g.in[t / 4].covered;
        switch (i.flow) {
        case Flow::kNext:
        case Flow::kIsb:
            if (next) out.push_back({last + 1, 0});
            break;
        case Flow::kCond:
            if (next) out.push_back({last + 1, 0});
            if (tgt) out.push_back({uint32_t(t / 4), 0});
            break;
        case Flow::kJump:
            if (tgt) out.push_back({uint32_t(t / 4), 0});
            break;
        case Flow::kCall:
            if (tgt) out.push_back({uint32_t(t / 4), 3});
            if (next) out.push_back({last + 1, 1});
            break;
        case Flow::kCallInd:
            if (next) out.push_back({last + 1, 1});
            break;
        case Flow::kSvc:
            if (next) out.push_back({last + 1, 2});
            break;
        case Flow::kInd: break;
        }
    };
    auto block_last = [&](uint32_t s) {
        uint32_t l = s;
        while (g.in[l].flow == Flow::kNext && l + 1 < kWords && g.in[l + 1].covered && !g.in[l + 1].start) ++l;
        return l;
    };
    // The state an edge carries out of a block (q: the state at its end).
    auto along = [&](const Edge& e, MState q) {
        if (e.kind == 1) {
            for (uint32_t r = 0; r <= 18; ++r) claim(q, r);
            claim(q, 30);
            q.warm &= kSpWarm;
        } else if (e.kind == 2) {
            claim(q, 0);
            q.warm = 0;
        } else if (e.kind == 3) {
            q.warm = 0;
        }
        return q;
    };
    // Into d: its slots warm on every edge so far, a register's origin
    // where they agree (else its own slot, cold).
    auto join = [&](MState& d, const MState& q) {
        MState j = d;
        j.warm &= q.warm;
        for (uint32_t r = 0; r < 31; ++r) {
            if (q.p[r] == kTop || q.p[r] == j.p[r]) continue;
            if (j.p[r] == kTop) j.p[r] = q.p[r];
            else claim(j, r);
        }
        const bool changed = j.p != d.p || j.warm != d.warm;
        d = j;
        return changed;
    };
    std::vector<Edge> es;
    for (uint32_t s = 0; s < kWords; ++s) {
        if (!g.in[s].covered || !g.in[s].start) continue;
        const uint32_t l = block_last(s);
        succ(l, es);
        for (const Edge& e : es) {
            preds[e.to] = 1;
            if (e.to <= l) has_back[e.to] = 1;
        }
    }
    // entered from outside: blocks without predecessors, then in word order
    // the first block of each part of the unit those do not reach
    std::vector<uint32_t> work, stack;
    auto reach = [&](uint32_t s0) {
        seed[s0] = 1;
        in[s0] = own;
        stack.assign(1, s0);
        reached[s0] = 1;
        while (!stack.empty()) {
            const uint32_t s = stack.back();
            stack.pop_back();
            succ(block_last(s), es);
            for (const Edge& e : es)
                if (!reached[e.to]) {
                    reached[e.to] = 1;
                    stack.push_back(e.to);
                }
        }
    };
    for (uint32_t s = 0; s < kWords; ++s)
        if (g.in[s].covered && g.in[s].start && !preds[s]) reach(s);
    for (uint32_t s = 0; s < kWords; ++s)
        if (g.in[s].covered && g.in[s].start && !reached[s]) reach(s);
    // Pass 1: every edge. A register's origin only goes from unknown to a
    // slot to its own and a warm bit only goes, so this ends; the bound is a
    // guard (past it no slot is taken as warm).
    for (uint32_t s = 0; s < kWords; ++s)
        if (g.in[s].covered && g.in[s].start) work.push_back(s);
    std::vector<uint8_t> queued(kWords, 0);
    for (uint32_t s : work) queued[s] = 1;
    auto run = [&](auto&& edge_ok, auto&& state_of) {
        size_t steps = 0;
        while (!work.empty() && ++steps < 64 * size_t(kWords)) {
            const uint32_t s = work.back();
            work.pop_back();
            queued[s] = 0;
            MState m = state_of(s);
            if (m.warm == ~0ull && m.p == top.p) continue;  // not reached yet
            const uint32_t l = block_last(s);
            for (uint32_t w = s; w <= l; ++w) transfer_memo(g, w, m);
            succ(l, es);
            for (const Edge& e : es) {
                if (!edge_ok(e, l)) continue;
                if (join(in[e.to], along(e, m)) && !queued[e.to]) {
                    queued[e.to] = 1;
                    work.push_back(e.to);
                }
            }
        }
        return work.empty();
    };
    bool settled = run([](const Edge&, uint32_t) { return true; }, [&](uint32_t s) { return in[s]; });
    // Pass 2: a loop's head takes the slots its backward edges write (pass 1's
    // states), less those its joins gave to other pointers; the other blocks
    // join their forward edges again from there.
    std::vector<uint64_t> head(kWords, ~0ull);
    if (settled) {
        for (uint32_t s = 0; s < kWords; ++s) {
            if (!g.in[s].covered || !g.in[s].start) continue;
            MState m = in[s];
            const uint32_t l = block_last(s);
            for (uint32_t w = s; w <= l; ++w) transfer_memo(g, w, m);
            succ(l, es);
            for (const Edge& e : es) {
                if (e.to > l) continue;
                MState q = along(e, m);
                MState h = in[e.to];
                h.warm = ~0ull;
                join(h, q);  // the claims a differing origin makes
                head[e.to] &= q.warm & h.warm;
            }
        }
        std::vector<MState> first = in;
        for (uint32_t s = 0; s < kWords; ++s) {
            if (!g.in[s].covered || !g.in[s].start) continue;
            if (seed[s] && !has_back[s]) continue;
            in[s].warm = has_back[s] ? head[s] : ~0ull;
            if (!seed[s] && !has_back[s]) in[s].p = top.p;
        }
        for (uint32_t s = 0; s < kWords; ++s)
            if (g.in[s].covered && g.in[s].start && !queued[s]) {
                queued[s] = 1;
                work.push_back(s);
            }
        // heads stay as set; the others take their forward edges
        settled = run([&](const Edge& e, uint32_t l) { return e.to > l && !has_back[e.to]; },
                      [&](uint32_t s) { return in[s]; });
        if (!settled) in = first;
    }
    g.prov.assign(kWords, top.p);
    g.warm.assign(kWords, 0);
    g.memo_used = 0;
    for (uint32_t s = 0; s < kWords; ++s) {
        if (!g.in[s].covered || !g.in[s].start) continue;
        MState m = in[s];
        for (uint32_t r = 0; r < 32; ++r)
            if (m.p[r] == kTop) m.p[r] = uint8_t(r);
        if (!settled || m.warm == ~0ull) m.warm = 0;
        const uint32_t l = block_last(s);
        for (uint32_t w = s; w <= l; ++w) {
            g.prov[w] = m.p;
            g.warm[w] = m.warm;
            uint32_t base;
            bool write;
            const bool member = g.run_of[w] >= 0 && g.runs[size_t(g.run_of[w])].first != w;  // no probe
            if (!member && access_of(g, w, &base, &write)) {
                const uint32_t slot = base == 31 ? 31 : (m.p[base] < 32 ? m.p[base] : base);
                const uint64_t bit = 1ull << (slot + (write ? 32 : 0));
                if (m.warm & bit) g.memo_used |= bit;
            }
            transfer_memo(g, w, m);
        }
    }
}

namespace {

constexpr uint32_t kMergeWindow = 256;  // the fill descriptor's size field

// An access a merged run may hold: offset addressing, no writeback, not
// ordered, not a prefetch.
bool mergeable(const Gen& g, uint32_t w, Acc* acc) {
    const Insn& i = g.in[w];
    if (!i.covered || i.cls != Cls::kMem || !decode_acc(i, acc)) return false;
    return !acc->prefetch && !acc->ordered && acc->mode == Mode::kOff;
}

bool writes_base(const Acc& a) {
    if (a.store || a.rn == 31) return false;
    return a.rt == a.rn || (a.pair && a.rt2 == a.rn);
}

// Every member's offset from lo fits its host form ([x16, #d]: LDUR/STUR
// imm9 0..255, LDP/STP imm7 scaled).
bool fits(const std::vector<Acc>& m, int64_t lo, int64_t hi) {
    if (hi - lo > kMergeWindow) return false;
    for (const Acc& a : m) {
        const int64_t d = a.off - lo;
        if (d < 0 || d > 255) return false;
        if (a.pair && (d % (int64_t(1) << a.size) || d / (int64_t(1) << a.size) > 63)) return false;
    }
    return true;
}

void transfer(Gen& g, const Acc& acc, bool merged, int64_t d) {
    Asm& a = g.a;
    auto host_of = [&](uint32_t r) -> uint32_t { return r == 31 ? 31 : g.hreg(r); };
    if (!merged && (acc.pair || acc.ordered)) a.add_reg(true, kS16, kS16, kS17);
    if (acc.pair) {
        const uint32_t h1 = host_of(acc.rt), h2 = host_of(acc.rt2);
        const Reg r1 = h1 == kNoReg ? kS17 : (h1 == 31 ? kZR : R(h1));
        const Reg r2 = h2 == kNoReg ? kS30 : (h2 == 31 ? kZR : R(h2));
        if (acc.store) {
            if (h1 == kNoReg) a.ldr_u(3, kS17, kState, state_off(acc.rt));
            if (h2 == kNoReg) a.ldr_u(3, kS30, kState, state_off(acc.rt2));
        }
        const uint32_t imm = merged ? uint32_t(d >> acc.size) & 0x7f : 0;
        a.renamed(acc.host | (imm << 15), {{0, r1}, {10, r2}, {5, kS16}});
        if (!acc.store) {
            if (h1 == kNoReg) a.str_u(3, kS17, kState, state_off(acc.rt));
            if (h2 == kNoReg) a.str_u(3, kS30, kState, state_off(acc.rt2));
        }
        return;
    }
    const uint32_t h = host_of(acc.rt);
    const Reg rt = h == kNoReg ? kS30 : (h == 31 ? kZR : R(h));
    if (acc.store && h == kNoReg) a.ldr_u(3, kS30, kState, state_off(acc.rt));
    if (merged) {
        // LDUR/STUR family of the same size and opc: size 111 0 00 opc 0 imm9 00
        const uint32_t w = 0x38000000u | (acc.host & 0xC0C00000u) | ((uint32_t(d) & 0x1ff) << 12);
        a.renamed(w, {{0, rt}, {5, kS16}});
    } else if (acc.ordered) {
        a.renamed(acc.host, {{0, rt}, {5, kS16}});
    } else {
        a.renamed(acc.host, {{0, rt}, {5, kS16}, {16, kS17}});
    }
    if (!acc.store && h == kNoReg) a.str_u(3, kS30, kState, state_off(acc.rt));
}

// A data-processing instruction a run may hold between its members: it
// neither writes the base nor uses the scratch registers that hold the
// window's host address.
bool passes(const Gen& g, uint32_t w, uint32_t base) {
    const Insn& i = g.in[w];
    DpRegs d;
    if (!i.covered || i.cls != Cls::kDp || !dp_regs(g, i, &d)) return false;
    return !d.scratch && !(d.write & (1u << base));
}

}  // namespace

void plan_merges(Gen& g) {
    if (g.flags & VAN_CODEGEN_F_NO_MERGE) return;
    for (uint32_t w = 0; w < kWords;) {
        Acc first;
        if (!mergeable(g, w, &first)) {
            ++w;
            continue;
        }
        std::vector<Acc> m{first};
        const uint32_t bytes0 = (first.pair ? 2u : 1u) << first.size;
        int64_t lo = first.off, hi = first.off + bytes0;
        uint32_t e = w;  // the last member
        uint32_t members = 1;
        for (uint32_t k = w + 1; k < kWords && !writes_base(m.back()); ++k) {
            if (g.in[k].start) break;
            Acc n;
            if (!mergeable(g, k, &n)) {
                if (g.flags & VAN_CODEGEN_F_NARROW_MERGE) break;
                if (passes(g, k, first.rn)) continue;
                break;
            }
            if (n.rn != first.rn || n.store != first.store) break;
            const uint32_t nb = (n.pair ? 2u : 1u) << n.size;
            const int64_t nlo = std::min(lo, n.off), nhi = std::max(hi, n.off + int64_t(nb));
            m.push_back(n);
            if (!fits(m, nlo, nhi)) {
                m.pop_back();
                break;
            }
            lo = nlo;
            hi = nhi;
            e = k;
            ++members;
        }
        if (e > w) {
            const int32_t r = int32_t(g.runs.size());
            g.runs.push_back({w, e, first.rn, lo, uint32_t(hi - lo), first.store});
            for (uint32_t k = w; k <= e; ++k) g.run_of[k] = r;
            g.st.merged_accesses += members - 1;
        }
        w = e + 1;
    }
}

void single(Gen& g, const Acc& acc);

// Run r member by member, each with its own probe, then on to the code after
// the run; labels[k] is member k's start. A window the fill helper refuses (it
// crosses a page) is done this way from the probing word, as the gadget path
// does, so only a member whose own access it refuses leaves through X2.
void split_run(Gen& g, const Gen::MergeRun& r, const std::vector<Label>& labels) {
    Asm& a = g.a;
    const uint32_t cur = g.cur;
    uint32_t block_start = r.first;
    while (block_start > 0 && !g.in[block_start].start) --block_start;
    const uint32_t charge = g.in[block_start].charge;
    for (uint32_t w = r.first; w <= r.last; ++w) {
        g.cur = w;
        a.bind(labels[w - r.first]);
        Acc acc;
        if (g.in[w].cls == Cls::kDp) lower_dp(g, g.in[w]);  // between members
        else if (decode_acc(g.in[w], &acc)) single(g, acc);
        else std::abort();
        // the block's charge after its last instruction (lower_all's rule for one that falls through)
        if (w == block_start + charge - 1) a.sub_imm(true, kBudget, kBudget, charge);
    }
    g.cur = cur;
    const uint32_t next = r.last + 1;
    if (next == kWords) g.goto_target(4096, true, kWords);
    else if (!g.in[next].covered) a.b(g.exit_to(g.off_of(next), VAN_UNIT_EXIT_STEP));
    else a.b(g.body[next]);
}

// x16 = host address of the run's window start (probe of the whole window);
// a window the fill helper refuses goes member by member (split_run) from the
// current word.
void run_probe(Gen& g, const Gen::MergeRun& r, bool window) {
    Asm& a = g.a;
    const size_t ri = size_t(&r - g.runs.data());
    if (g.split.size() < g.runs.size()) g.split.resize(g.runs.size());
    std::vector<Label>& labels = g.split[ri];
    const bool made = !labels.empty();
    if (!made)
        for (uint32_t w = r.first; w <= r.last; ++w) labels.push_back(a.label());
    const Label split = labels[g.cur - r.first];
    const Label start = a.label(), access = a.label();
    a.bind(start);
    addr_imm(g, r.base, r.lo);
    const uint32_t slot = memo_slot(g, r.base);
    if (window && r.base == 31 && slot == kNoMemo)
        spw_probe(g, start, access, r.bytes, r.write, [&] { addr_imm(g, r.base, r.lo); }, &split);
    else probe(g, start, r.bytes, r.write, 0, &split, slot);
    if (!made) {
        ColdScope c(a);
        split_run(g, r, labels);
    }
    a.bind(access);
    a.add_reg(true, kS16, kS16, kS17);
}

void mid_entry(Gen& g, uint32_t word) {
    const int32_t ri = g.run_of[word];
    if (ri < 0 || g.runs[size_t(ri)].first == word) return;
    run_probe(g, g.runs[size_t(ri)], false);
}

// One access with its own probe (the current word, not merged).
void single(Gen& g, const Acc& acc) {
    Asm& a = g.a;
    const uint32_t bytes = (acc.pair ? 2u : 1u) << acc.size;
    const bool sp = acc.mode != Mode::kLit && acc.rn == 31;
    const Label start = a.label(), access = a.label();
    a.bind(start);
    emit_address(g, acc);
    if (acc.ordered && bytes > 1) {  // alignment first, like the gadget
        a.and_imm(true, kS30, kS16, bytes - 1);
        a.cbnz(true, kS30, g.step(g.cur));
    }
    // a register offset's page follows the index (strcmp's [x0, x10] with
    // x10 = x1 - x0 reads the other string), so its slot is the index's
    const uint32_t slot = acc.mode == Mode::kLit ? kNoMemo
                          : memo_slot(g, acc.mode == Mode::kReg && acc.rm != 31 ? acc.rm : acc.rn);
    if (sp && slot == kNoMemo) spw_probe(g, start, access, bytes, acc.store, [&] { emit_address(g, acc); });
    else probe(g, start, bytes, acc.store, 0, nullptr, slot);
    a.bind(access);
    transfer(g, acc, false, 0);

    // base writeback, after the access
    if (writeback(acc) && acc.off) {
        const uint32_t hb = g.hreg(acc.rn);
        if (hb != kNoReg) {
            a.add_any(R(hb), R(hb), acc.off, kS16);
        } else {
            a.ldr_u(3, kS16, kState, state_off(acc.rn));
            a.add_any(kS16, kS16, acc.off, kS17);
            a.str_u(3, kS16, kState, state_off(acc.rn));
        }
    }
}

void lower_mem(Gen& g, const Insn& i) {
    Acc acc;
    if (!decode_acc(i, &acc)) std::abort();
    if (acc.prefetch) return;  // PRFM: no effect
    const bool sp = acc.mode != Mode::kLit && acc.rn == 31;
    if (sp) sp_check(g);
    if (g.run_of[g.cur] >= 0) {
        const Gen::MergeRun& r = g.runs[size_t(g.run_of[g.cur])];
        if (r.first == g.cur) run_probe(g, r, true);
        transfer(g, acc, true, acc.off - r.lo);
        return;
    }
    single(g, acc);
}

}  // namespace van::cg
