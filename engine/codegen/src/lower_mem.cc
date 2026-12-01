// SPDX-License-Identifier: GPL-2.0-or-later
//
// Integer loads and stores (abi.md §14, §19.1-§19.2). The address goes to x16
// and is untagged (TBI); an inline probe of the read or write TLB accepts it
// when the entry at the first byte's page is tagged with the last byte's
// page (one compare, no flags; a page-crossing access never hits); the
// access is the host instruction of the same kind at [x16, x17] (x17 the
// addend). SP-based accesses check the SP window first and SP's alignment
// once per path. A miss calls RH_FILL and retries, or leaves through X2 at
// the instruction with nothing done: probes precede every effect, including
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
    return r == 31 ? uint32_t(VAN_RGN_TLB_MEMO_SP) : r;
}

namespace {

// x30 = 0 when the TLB entry of x16's page holds the page of the access's
// last byte; x17 = its addend.
void tlb_lookup(Gen& g, uint32_t size, bool write) {
    Asm& a = g.a;
    a.ubfx(kS17, kS16, 12, VAN_TLB_BITS);
    a.add_reg(true, kS17, write ? kWtlb : kRtlb, kS17, LSL, 4);
    a.ldp(true, kS30, kS17, kS17, 0);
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
    a.cbz(true, kS16, start);
    a.b(fail);
}

}  // namespace

void probe(Gen& g, Label start, uint32_t size, bool write, uint32_t extra, const Label* refuse, uint32_t slot) {
    Asm& a = g.a;
    const Label fail = refuse ? *refuse : g.step(g.cur);  // made before the cold code below
    if (slot == kNoMemo) {
        tlb_lookup(g, size, write);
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
    const int32_t moff = VAN_RGN_TLB_MEMO(int32_t(slot));
    a.ldp(true, kS30, kS17, tlb, moff);
    a.eor_reg(true, kS30, kS16, kS30);
    if (size > 1) a.add_imm(true, kS30, kS30, size - 1);
    a.lsr(kS30, kS30, 12);
    const Label miss = a.label(), hit = a.label();
    a.cbnz(true, kS30, miss);
    a.bind(hit);
    ColdScope c(a);
    a.bind(miss);
    tlb_lookup(g, size, write);
    const Label fill = a.label();
    a.cbnz(true, kS30, fill);
    a.and_imm(true, kS30, kS16, ~uint64_t(0xfff));
    a.stp(true, kS30, kS17, tlb, moff);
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
    if (g.flags & 0x100u) {  // a unit too large for TBNZ's range to the cold stubs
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
        uint32_t e = w;
        while (e + 1 < kWords && !writes_base(m.back())) {
            Acc n;
            if (g.in[e + 1].start || !mergeable(g, e + 1, &n) || n.rn != first.rn || n.store != first.store) break;
            const uint32_t nb = (n.pair ? 2u : 1u) << n.size;
            const int64_t nlo = std::min(lo, n.off), nhi = std::max(hi, n.off + int64_t(nb));
            m.push_back(n);
            if (!fits(m, nlo, nhi)) {
                m.pop_back();
                break;
            }
            lo = nlo;
            hi = nhi;
            ++e;
        }
        if (e > w) {
            const int32_t r = int32_t(g.runs.size());
            g.runs.push_back({w, e, first.rn, lo, uint32_t(hi - lo), first.store});
            for (uint32_t k = w; k <= e; ++k) g.run_of[k] = r;
            g.st.merged_accesses += e - w;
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
        Acc acc;
        if (!decode_acc(g.in[w], &acc)) std::abort();
        g.cur = w;
        a.bind(labels[w - r.first]);
        single(g, acc);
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
    const uint32_t slot = acc.mode == Mode::kLit ? kNoMemo : memo_slot(g, acc.rn);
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
