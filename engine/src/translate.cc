// SPDX-License-Identifier: GPL-2.0-or-later
//
// Block builder and the per-form emitters named in src/decode/a64.tbl.
//
// A block starts at any guest PC and runs straight through until an
// unconditional branch, an exception-generating or undefined instruction,
// ISB, IC IVAU, the end of the 4 KiB guest page, or max_block_insns. A
// conditional branch leaves through a link on the taken side and falls
// through inline.
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <new>
#include <type_traits>

#include "internal.h"

namespace van {

namespace {

inline uint32_t bits(uint32_t v, unsigned hi, unsigned lo) {
    return (v >> lo) & ((1u << (hi - lo + 1)) - 1);
}
inline int64_t sext(uint64_t v, unsigned width) {
    const uint64_t m = 1ull << (width - 1);
    v &= (width == 64) ? ~0ull : ((1ull << width) - 1);
    return int64_t((v ^ m) - m);
}
inline uint64_t op3(uint32_t rd, uint32_t rn, uint32_t rm = 0, uint32_t a = 0) {
    return uint64_t(rd) | (uint64_t(rn) << 8) | (uint64_t(rm) << 16) | (uint64_t(a) << 24);
}
inline uint64_t ldst_op(uint32_t rt, uint32_t rn, uint32_t rm, int64_t off) {
    return uint64_t(rt) | (uint64_t(rn) << 8) | (uint64_t(rm) << 16) | (uint64_t(off) << 24);
}
inline bool fits_signed(int64_t v, unsigned width) {
    return v >= -(int64_t(1) << (width - 1)) && v < (int64_t(1) << (width - 1));
}

constexpr uint32_t kRecLinkSize = sizeof(Link);
constexpr uint32_t kRecBlSize = sizeof(BlRec);
constexpr uint32_t kRecBlrSize = sizeof(BlrRec);

}  // namespace

// ---- Tx -------------------------------------------------------------------------

uint32_t Tx::fetch(uint64_t p) {
    if (p < start_pc || (p & kPageMask) != (start_pc & kPageMask)) std::abort();  // not in the block
    const uint32_t i = uint32_t((p - start_pc) >> 2);
    while (ncode <= i) {
        const uint64_t q = start_pc + 4ull * ncode;
        code[ncode++] = __atomic_load_n(reinterpret_cast<const uint32_t*>(page + (q & ~kPageMask)),
                                        __ATOMIC_RELAXED);
    }
    return code[i];
}

bool Tx::peek(uint32_t k, uint32_t* insn) {
    const uint64_t p = pc + 4ull * k;
    if (idx + k >= max_insns) return false;
    if ((p & kPageMask) != (start_pc & kPageMask)) return false;
    if (stop && stop[(p & ~kPageMask) >> 2]) return false;  // an exit block does not fuse past its end
    *insn = fetch(p);
    return true;
}

void Tx::next_insn() {
    pc += 4;
    idx += 1;
    slot_start.push_back(uint16_t(w.size()));
}

void Tx::emit(Gid g, uint64_t op) {
    note(g);
    w.push_back(gaddr(g));
    w.push_back(op);
}

void Tx::data(uint64_t a, uint64_t b) {
    w.push_back(a);
    w.push_back(b);
}

uint32_t Tx::link(uint64_t target) {
    recs.push_back({kLink, target, 0, 0});
    return uint32_t(recs.size() - 1);
}

uint32_t Tx::bl_rec(uint64_t ret_pc, uint64_t target) {
    const uint32_t ret = link(ret_pc);
    recs.push_back({kBl, ret_pc, target, ret});
    return uint32_t(recs.size() - 1);
}

uint32_t Tx::blr_rec(uint64_t ret_pc, uint32_t rn_slot) {
    const uint32_t ret = link(ret_pc);
    recs.push_back({kBlr, ret_pc, rn_slot, ret});
    return uint32_t(recs.size() - 1);
}

void Tx::emit_rec(Gid g, uint32_t rec, uint32_t shift, uint64_t low) {
    note(g);
    w.push_back(gaddr(g));
    fixes.push_back({uint32_t(w.size()), rec, shift, low});
    w.push_back(0);
}

void Tx::data_rec(uint32_t rec, uint64_t second) {
    fixes.push_back({uint32_t(w.size()), rec, 0, 0});
    w.push_back(0);
    w.push_back(second);
}

void Tx::emit_const(uint32_t slot, uint64_t value) {
    if (fits_signed(int64_t(value), 56)) {
        emit(G_movc, uint64_t(slot) | (value << 8));
    } else {
        emit(G_movc64, slot);
        data(value);
    }
}

void Tx::exit_insn(uint32_t kind, uint32_t flags, uint32_t insn) {
    emit(G_exit_insn, pc);
    data((uint64_t(kind) << 40) | (uint64_t(flags) << 32) | insn);
    ended = true;
}

void Tx::goto_pc(uint64_t target) {
    emit_rec(G_b, link(target), 0, 0);
    ended = true;
}

// ---- emitters ------------------------------------------------------------------

namespace {

// B.cond after a flag-setting compare: returns the condition and target.
bool next_is_bcond(Tx& t, uint32_t* cond, uint64_t* target) {
    uint32_t n;
    if (!t.peek(1, &n)) return false;
    if ((n & 0xff000010u) != 0x54000000u) return false;
    const uint32_t c = n & 0xf;
    if (c >= 14) return false;
    *cond = c;
    *target = t.pc + 4 + uint64_t(sext(bits(n, 23, 5), 19) * 4);
    return true;
}

enum FusedKind {
    kCmpImmW, kCmpImmX, kCmnImmW, kCmnImmX, kCmpRegW, kCmpRegX,
    kCmnRegW, kCmnRegX, kTstRegW, kTstRegX, kTstImmW, kTstImmX
};

// Emits the fused compare-and-branch head for the B.cond that follows.
void emit_fused_cmp(Tx& t, FusedKind kind, uint64_t op, uint64_t mask, uint32_t cond,
                    uint64_t target) {
    const uint32_t l = t.link(target);
    t.note(kFusedCmpBr[kind][cond]);
    t.w.push_back(gaddr(kFusedCmpBr[kind][cond]));
    t.w.push_back(op);
    t.data_rec(l, mask);
    t.next_insn();  // the B.cond has no entry of its own
}

void emit_mov(Tx& t, uint32_t sf, uint32_t rd_slot, uint32_t rn_slot) {
    t.emit(sf ? G_mov_x : G_mov_w, op3(rd_slot, rn_slot));
}

int ldst_kind(uint32_t size, uint32_t opc) {  // index into kLdSt; -1 unallocated, -2 PRFM
    if (size < 2) return int(size * 4 + opc);
    if (size == 2) return opc < 3 ? int(8 + opc) : -1;
    if (opc < 2) return int(11 + opc);
    return opc == 2 ? -2 : -1;
}
bool ldst_is_store(int kind) { return kind == 0 || kind == 4 || kind == 8 || kind == 11; }

}  // namespace

bool emit_udf(Tx& t, uint32_t insn) {
    t.exit_insn(VAN_EXIT_UNDEFINED, 0, insn);
    return true;
}
bool emit_undef(Tx& t, uint32_t insn) {
    t.exit_insn(VAN_EXIT_UNDEFINED, 0, insn);
    return true;
}
bool emit_unimpl(Tx& t, uint32_t insn) {
    t.exit_insn(VAN_EXIT_UNDEFINED, VAN_EXIT_F_UNIMPLEMENTED, insn);
    return true;
}
bool emit_svc(Tx& t, uint32_t insn) {
    t.exit_insn(VAN_EXIT_SYSCALL, 0, insn);
    return true;
}
bool emit_brk(Tx& t, uint32_t insn) {
    t.exit_insn(VAN_EXIT_BREAKPOINT, 0, insn);
    return true;
}
bool emit_hlt(Tx& t, uint32_t insn) {
    t.exit_insn(VAN_EXIT_UNDEFINED, 0, insn);
    return true;
}

bool emit_adr(Tx& t, uint32_t insn) {
    const uint32_t rd = bits(insn, 4, 0);
    const int64_t imm = sext((bits(insn, 23, 5) << 2) | bits(insn, 30, 29), 21);
    const bool page = insn >> 31;
    const uint64_t value = page ? (t.pc & ~0xfffull) + uint64_t(imm << 12) : t.pc + uint64_t(imm);
    uint32_t n;
    if (page && rd != 31 && fits_signed(int64_t(value), 56) && t.peek(1, &n)) {
        // ADRP + ADD Xd, Xrd, #imm (64-bit, no flags)
        if ((n & 0xff800000u) == 0x91000000u && bits(n, 9, 5) == rd) {
            const uint64_t add = uint64_t(bits(n, 21, 10)) << (bits(n, 22, 22) * 12);
            const uint32_t rd2 = bits(n, 4, 0);
            if (rd2 == rd) {
                t.emit_const(rd, value + add);
            } else {
                t.emit(G_movc2, op3(rd, wsp(rd2)));
                t.data(value, value + add);
            }
            t.next_insn();
            return true;
        }
        // ADRP + LDR Xt/Wt, [Xrd, #imm12] (unsigned offset)
        const uint32_t sz = bits(n, 31, 30);
        if ((n & 0x3fc00000u) == 0x39400000u && sz >= 2 && bits(n, 9, 5) == rd) {
            const uint32_t rt = bits(n, 4, 0);
            const int64_t off = int64_t(bits(n, 21, 10)) << sz;
            const uint64_t addr = value + uint64_t(off);
            t.note(kAdrpLdr[sz == 3 ? 1 : 0]);
            t.w.push_back(gaddr(kAdrpLdr[sz == 3 ? 1 : 0]));
            t.w.push_back(op3(rd, ws(rt)));
            t.data(addr, value);
            t.emit_const(rd, value);  // original ADRP (16 bytes)
            t.next_insn();
            t.emit(kLdSt[sz == 3 ? 12 : 9][0][0], ldst_op(ws(rt), rsp(rd), 0, off));
            return true;
        }
    }
    t.emit_const(ws(rd), value);
    return true;
}

bool emit_addsub_imm(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, op = bits(insn, 30, 30), s = bits(insn, 29, 29);
    const uint64_t imm = uint64_t(bits(insn, 21, 10)) << (bits(insn, 22, 22) * 12);
    const uint32_t rn = bits(insn, 9, 5), rd = bits(insn, 4, 0);
    if (s && rd == 31) {
        uint32_t cond;
        uint64_t target;
        if (next_is_bcond(t, &cond, &target)) {
            const FusedKind k = FusedKind((op ? kCmpImmW : kCmnImmW) + sf);
            emit_fused_cmp(t, k, op3(0, rsp(rn)) | (imm << 32), 0, cond, target);
            return true;
        }
    }
    if (!s && imm == 0) {
        emit_mov(t, sf, wsp(rd), rsp(rn));
        return true;
    }
    t.emit(kAddSubImm[op * 2 + s][sf], op3(s ? ws(rd) : wsp(rd), rsp(rn)) | (imm << 32));
    return true;
}

bool emit_logic_imm(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, opc = bits(insn, 30, 29), n = bits(insn, 22, 22);
    const uint32_t immr = bits(insn, 21, 16), imms = bits(insn, 15, 10);
    const uint32_t rn = bits(insn, 9, 5), rd = bits(insn, 4, 0);
    if (!sf && n) return false;
    uint64_t wmask, tmask;
    if (!decode_bit_masks(n, imms, immr, true, sf ? 64 : 32, &wmask, &tmask)) return false;
    const uint32_t dst = opc == 3 ? ws(rd) : wsp(rd);
    if (opc == 1 && rn == 31) {  // MOV (bitmask immediate)
        t.emit_const(dst, wmask);
        return true;
    }
    if (opc == 3 && rd == 31) {
        uint32_t cond;
        uint64_t target;
        if (next_is_bcond(t, &cond, &target)) {
            if (sf)
                emit_fused_cmp(t, kTstImmX, op3(0, rs(rn)), wmask, cond, target);
            else
                emit_fused_cmp(t, kTstImmW, op3(0, rs(rn)) | (wmask << 32), 0, cond, target);
            return true;
        }
    }
    if (sf) {
        t.emit(kLogicImm[opc][1], op3(dst, rs(rn)));
        t.data(wmask);
    } else {
        t.emit(kLogicImm[opc][0], op3(dst, rs(rn)) | (wmask << 32));
    }
    return true;
}

bool emit_movw(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, opc = bits(insn, 30, 29), hw = bits(insn, 22, 21);
    const uint64_t imm16 = bits(insn, 20, 5);
    const uint32_t rd = bits(insn, 4, 0);
    if (!sf && hw >= 2) return false;
    if (opc == 3) {
        t.emit(kMovk[sf][hw], uint64_t(ws(rd)) | (imm16 << 16));
        return true;
    }
    uint64_t v = imm16 << (16 * hw);
    if (opc == 0) v = ~v;
    if (!sf) v &= 0xffffffffull;
    t.emit_const(ws(rd), v);
    return true;
}

bool emit_bitfield(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, opc = bits(insn, 30, 29), n = bits(insn, 22, 22);
    const uint32_t immr = bits(insn, 21, 16), imms = bits(insn, 15, 10);
    const uint32_t rn = bits(insn, 9, 5), rd = bits(insn, 4, 0);
    const uint32_t size = sf ? 64 : 32;
    if (sf != n) return false;
    if (!sf && (immr >= 32 || imms >= 32)) return false;
    const uint32_t d = ws(rd), s = rs(rn);
    if (opc == 2 && imms == size - 1) {  // LSR
        t.emit(kShiftAmt[1][sf], op3(d, s, immr));
        return true;
    }
    if (opc == 2 && imms + 1 == immr) {  // LSL
        t.emit(kShiftAmt[0][sf], op3(d, s, size - 1 - imms));
        return true;
    }
    if (opc == 0 && imms == size - 1) {  // ASR
        t.emit(kShiftAmt[2][sf], op3(d, s, immr));
        return true;
    }
    uint64_t wmask, tmask;
    if (!decode_bit_masks(n, imms, immr, false, size, &wmask, &tmask)) return false;
    if (opc == 0) {
        t.emit(kBitfield[sf][0], op3(d, s, immr, size - 1 - imms));
        t.data(wmask & tmask, tmask);
    } else {
        t.emit(kBitfield[sf][opc], op3(d, s, immr));
        t.data(wmask & tmask);
    }
    return true;
}

bool emit_extr(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, n = bits(insn, 22, 22), rm = bits(insn, 20, 16);
    const uint32_t lsb = bits(insn, 15, 10), rn = bits(insn, 9, 5), rd = bits(insn, 4, 0);
    if (sf != n) return false;
    if (!sf && lsb >= 32) return false;
    if (lsb == 0) {
        emit_mov(t, sf, ws(rd), rs(rm));
        return true;
    }
    t.emit(kExtr[sf], op3(ws(rd), rs(rn), rs(rm), lsb));
    return true;
}

bool emit_addsub_reg(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, op = bits(insn, 30, 30), s = bits(insn, 29, 29);
    const uint32_t shift = bits(insn, 23, 22), rm = bits(insn, 20, 16), amt = bits(insn, 15, 10);
    const uint32_t rn = bits(insn, 9, 5), rd = bits(insn, 4, 0);
    if (shift == 3) return false;
    if (!sf && amt >= 32) return false;
    if (s && rd == 31 && amt == 0) {
        uint32_t cond;
        uint64_t target;
        if (next_is_bcond(t, &cond, &target)) {
            const FusedKind k = FusedKind((op ? kCmpRegW : kCmnRegW) + sf);
            emit_fused_cmp(t, k, op3(0, rs(rn), rs(rm)), 0, cond, target);
            return true;
        }
    }
    const uint32_t sh = amt == 0 ? 0 : 1 + shift;
    t.emit(kAddSubShift[op * 2 + s][sh][sf], op3(ws(rd), rs(rn), rs(rm), amt));
    return true;
}

bool emit_addsub_ext(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, op = bits(insn, 30, 30), s = bits(insn, 29, 29);
    const uint32_t rm = bits(insn, 20, 16), option = bits(insn, 15, 13), amt = bits(insn, 12, 10);
    const uint32_t rn = bits(insn, 9, 5), rd = bits(insn, 4, 0);
    if (amt > 4) return false;
    t.emit(kAddSubExt[op * 2 + s][option][sf],
           op3(s ? ws(rd) : wsp(rd), rsp(rn), rs(rm), amt));
    return true;
}

bool emit_adc(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, op = bits(insn, 30, 30), s = bits(insn, 29, 29);
    t.emit(kAdc[op * 2 + s][sf],
           op3(ws(bits(insn, 4, 0)), rs(bits(insn, 9, 5)), rs(bits(insn, 20, 16))));
    return true;
}

bool emit_logic_reg(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, opc = bits(insn, 30, 29), shift = bits(insn, 23, 22);
    const uint32_t n = bits(insn, 21, 21), rm = bits(insn, 20, 16), amt = bits(insn, 15, 10);
    const uint32_t rn = bits(insn, 9, 5), rd = bits(insn, 4, 0);
    if (!sf && amt >= 32) return false;
    const uint32_t op = opc * 2 + n;
    if (op == 2 && rn == 31 && amt == 0) {  // MOV (register)
        emit_mov(t, sf, ws(rd), rs(rm));
        return true;
    }
    if (op == 6 && rd == 31 && amt == 0) {
        uint32_t cond;
        uint64_t target;
        if (next_is_bcond(t, &cond, &target)) {
            emit_fused_cmp(t, FusedKind(kTstRegW + sf), op3(0, rs(rn), rs(rm)), 0, cond, target);
            return true;
        }
    }
    const uint32_t sh = amt == 0 ? 0 : 1 + shift;
    t.emit(kLogicShift[op][sh][sf], op3(ws(rd), rs(rn), rs(rm), amt));
    return true;
}

bool emit_ccmp(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, op = bits(insn, 30, 30), rm = bits(insn, 20, 16);
    const uint32_t cond = bits(insn, 15, 12), imm = bits(insn, 11, 11);
    const uint32_t rn = bits(insn, 9, 5), nzcv = bits(insn, 3, 0);
    if (cond >= 14) {  // always: a plain compare
        if (imm)
            t.emit(kAddSubImm[op ? 3 : 1][sf], op3(kSlotSink, rs(rn)) | (uint64_t(rm) << 32));
        else
            t.emit(kAddSubShift[op ? 3 : 1][0][sf], op3(kSlotSink, rs(rn), rs(rm)));
        return true;
    }
    const uint64_t o = op3(0, rs(rn), imm ? rm : rs(rm)) | (uint64_t(nzcv) << 60);
    t.emit(kCcmp[op][imm][sf][cond], o);
    return true;
}

bool emit_csel(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, op = bits(insn, 30, 30), op2 = bits(insn, 10, 10);
    const uint32_t rm = bits(insn, 20, 16), cond = bits(insn, 15, 12);
    const uint32_t rn = bits(insn, 9, 5), rd = bits(insn, 4, 0);
    if (cond >= 14) {
        emit_mov(t, sf, ws(rd), rs(rn));
        return true;
    }
    t.emit(kCsel[op * 2 + op2][sf][cond], op3(ws(rd), rs(rn), rs(rm)));
    return true;
}

bool emit_dp3(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, op31 = bits(insn, 23, 21), o0 = bits(insn, 15, 15);
    const uint64_t o = op3(ws(bits(insn, 4, 0)), rs(bits(insn, 9, 5)), rs(bits(insn, 20, 16)),
                           rs(bits(insn, 14, 10)));
    switch (op31) {
    case 0: t.emit(kMadd[o0][sf], o); return true;
    case 1: t.emit(kMulLong[o0], o); return true;
    case 5: t.emit(kMulLong[2 + o0], o); return true;
    case 2: t.emit(kMulHigh[0], o); return true;
    case 6: t.emit(kMulHigh[1], o); return true;
    default: return false;
    }
}

bool emit_dp2(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, opcode = bits(insn, 15, 10);
    const uint64_t o = op3(ws(bits(insn, 4, 0)), rs(bits(insn, 9, 5)), rs(bits(insn, 20, 16)));
    if (opcode == 2 || opcode == 3) {
        t.emit(kDiv[opcode & 1][sf], o);
    } else if ((opcode & 0x3c) == 0x08) {
        t.emit(kShiftVar[opcode & 3][sf], o);
    } else if ((opcode & 0x38) == 0x10) {
        t.emit(kCrc[(opcode >> 2) & 1][opcode & 3], o);
    } else {
        return false;
    }
    return true;
}

bool emit_dp1(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, opcode = bits(insn, 15, 10);
    const uint64_t o = op3(ws(bits(insn, 4, 0)), rs(bits(insn, 9, 5)));
    switch (opcode) {
    case 0: t.emit(kOneSrc[0][sf], o); return true;                  // RBIT
    case 1: t.emit(kOneSrc[1][sf], o); return true;                  // REV16
    case 2: t.emit(sf ? kRev32[0] : kOneSrc[2][0], o); return true;  // REV32 / REV (W)
    case 3: t.emit(kOneSrc[2][1], o); return true;                   // REV (X)
    case 4: t.emit(kOneSrc[3][sf], o); return true;                  // CLZ
    case 5: t.emit(kOneSrc[4][sf], o); return true;                  // CLS
    default: return false;
    }
}

// ---- branches ---------------------------------------------------------------------

bool emit_bcond(Tx& t, uint32_t insn) {
    const uint32_t cond = insn & 0xf;
    const uint64_t target = t.pc + uint64_t(sext(bits(insn, 23, 5), 19) * 4);
    if (cond >= 14) {
        t.goto_pc(target);
        return true;
    }
    t.emit_rec(kBcc[cond], t.link(target), 0, 0);
    return true;
}

bool emit_b_imm(Tx& t, uint32_t insn) {
    const uint64_t target = t.pc + uint64_t(sext(insn & 0x3ffffff, 26) * 4);
    if (insn >> 31) {
        t.emit_rec(G_bl, t.bl_rec(t.pc + 4, target), 0, 0);
        t.ended = true;
    } else {
        t.goto_pc(target);
    }
    return true;
}

bool emit_cb(Tx& t, uint32_t insn) {
    const uint32_t sf = insn >> 31, nz = bits(insn, 24, 24), rt = bits(insn, 4, 0);
    const uint64_t target = t.pc + uint64_t(sext(bits(insn, 23, 5), 19) * 4);
    const Gid g = nz ? (sf ? G_cbnz_x : G_cbnz_w) : (sf ? G_cbz_x : G_cbz_w);
    t.emit_rec(g, t.link(target), 8, rs(rt));
    return true;
}

bool emit_tb(Tx& t, uint32_t insn) {
    const uint32_t bit = (bits(insn, 31, 31) << 5) | bits(insn, 23, 19);
    const uint32_t nz = bits(insn, 24, 24), rt = bits(insn, 4, 0);
    const uint64_t target = t.pc + uint64_t(sext(bits(insn, 18, 5), 14) * 4);
    t.emit_rec(nz ? G_tbnz : G_tbz, t.link(target), 16, rs(rt) | (bit << 8));
    return true;
}

bool emit_br(Tx& t, uint32_t insn) {
    const uint32_t opc = bits(insn, 24, 21), rn = rs(bits(insn, 9, 5));
    if (opc == 0) {
        t.emit(G_br, rn);
    } else if (opc == 1) {
        t.emit_rec(G_blr, t.blr_rec(t.pc + 4, rn), 0, 0);
    } else {
        t.emit(G_ret, rn);
    }
    t.ended = true;
    return true;
}

// ---- system -----------------------------------------------------------------------

// Hints (NOP, the PAC and BTI hints, YIELD, WFE, ...) and prefetches have
// no effect: they get no gadget, and their PC maps to the next entry.
bool emit_hint(Tx&, uint32_t) { return true; }
bool emit_clrex(Tx& t, uint32_t) {
    t.emit(G_clrex, 0);
    return true;
}
bool emit_dsb(Tx& t, uint32_t insn) {
    t.emit(kDsb[bits(insn, 11, 8)], 0);
    return true;
}
bool emit_dmb(Tx& t, uint32_t insn) {
    t.emit(kDmb[bits(insn, 11, 8)], 0);
    return true;
}
bool emit_isb(Tx& t, uint32_t) {
    t.emit(G_isb, 0);
    t.goto_pc(t.pc + 4);
    return true;
}

bool emit_sys_dc(Tx& t, uint32_t insn) {
    // ZVA zeroes through the write TLB; CVAC, CVAU and CIVAC maintain nothing
    // but fault like a read of their address.
    t.emit(bits(insn, 11, 8) == 0x4 ? G_dc_zva : G_dc_va, rs(bits(insn, 4, 0)));
    return true;
}

bool emit_sys_ic(Tx& t, uint32_t insn) {
    t.emit(G_ic_ivau, rs(bits(insn, 4, 0)));
    t.goto_pc(t.pc + 4);  // not reached: the helper always leaves the stream
    return true;
}

bool emit_mrs(Tx& t, uint32_t insn) {
    const uint32_t sysreg = bits(insn, 19, 5);  // o0:op1:CRn:CRm:op2
    const uint32_t rt = ws(bits(insn, 4, 0));
    auto reg = [](uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) {
        return (1u << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
    };
    if (sysreg == reg(3, 13, 0, 2)) t.emit(G_mrs_tpidr, rt);
    else if (sysreg == reg(3, 13, 0, 3)) t.emit(G_mrs_tpidrro, rt);
    else if (sysreg == reg(3, 4, 2, 0)) t.emit(G_mrs_nzcv, rt);
    else if (sysreg == reg(3, 4, 4, 0)) t.emit(G_mrs_fpcr, rt);
    else if (sysreg == reg(3, 4, 4, 1)) t.emit(G_mrs_fpsr, rt);
    else if (sysreg == reg(3, 14, 0, 0)) t.emit(G_mrs_cntfrq, rt);
    else if (sysreg == reg(3, 14, 0, 2)) t.emit(G_mrs_cntvct, rt);
    else if (sysreg == reg(3, 14, 0, 6)) t.emit(G_mrs_cntvctss, rt);
    else if (sysreg == reg(3, 0, 0, 1)) t.emit_const(rt, VAN_PROFILE_CTR_EL0);
    else if (sysreg == reg(3, 0, 0, 7)) t.emit_const(rt, VAN_PROFILE_DCZID_EL0);
    else if ((sysreg & ~0x7fu) == reg(0, 0, 0, 0)) {
        uint64_t v;
        if (!van_profile_id_reg(bits(insn, 11, 8), bits(insn, 7, 5), &v)) return false;
        t.emit_const(rt, v);
    } else {
        return false;
    }
    return true;
}

bool emit_msr(Tx& t, uint32_t insn) {
    const uint32_t sysreg = bits(insn, 19, 5);
    const uint32_t rt = rs(bits(insn, 4, 0));
    auto reg = [](uint32_t op1, uint32_t crn, uint32_t crm, uint32_t op2) {
        return (1u << 14) | (op1 << 11) | (crn << 7) | (crm << 3) | op2;
    };
    if (sysreg == reg(3, 13, 0, 2)) t.emit(G_msr_tpidr, rt);
    else if (sysreg == reg(3, 4, 2, 0)) t.emit(G_msr_nzcv, rt);
    else if (sysreg == reg(3, 4, 4, 0)) t.emit(G_msr_fpcr, rt);
    else if (sysreg == reg(3, 4, 4, 1)) t.emit(G_msr_fpsr, rt);
    else return false;
    return true;
}

// ---- loads and stores --------------------------------------------------------------

bool emit_ldst_uimm(Tx& t, uint32_t insn) {
    const uint32_t size = bits(insn, 31, 30), opc = bits(insn, 23, 22);
    const int kind = ldst_kind(size, opc);
    if (kind == -1) return false;
    if (kind == -2) return true;  // PRFM: no gadget
    const int64_t off = int64_t(bits(insn, 21, 10)) << size;
    const uint32_t rt = bits(insn, 4, 0), rn = bits(insn, 9, 5);
    const uint32_t rts = ldst_is_store(kind) ? rs(rt) : ws(rt);
    t.emit(kLdSt[kind][0][0], ldst_op(rts, rsp(rn), 0, off));
    return true;
}

bool emit_ldst_imm9(Tx& t, uint32_t insn) {
    const uint32_t size = bits(insn, 31, 30), opc = bits(insn, 23, 22), mode = bits(insn, 11, 10);
    const int kind = ldst_kind(size, opc);
    if (kind == -1) return false;
    if (kind == -2) return mode == 0;  // only PRFUM, no gadget
    const int64_t off = sext(bits(insn, 20, 12), 9);
    const uint32_t rt = bits(insn, 4, 0), rn = bits(insn, 9, 5);
    const uint32_t rts = ldst_is_store(kind) ? rs(rt) : ws(rt);
    const uint32_t m = mode == 1 ? 2 : mode == 3 ? 1 : 0;  // post / pre / offset
    t.emit(kLdSt[kind][m][0], ldst_op(rts, rsp(rn), 0, off));
    return true;
}

bool emit_ldst_reg(Tx& t, uint32_t insn) {
    const uint32_t size = bits(insn, 31, 30), opc = bits(insn, 23, 22);
    const uint32_t option = bits(insn, 15, 13), s = bits(insn, 12, 12);
    if (!(option & 2)) return false;
    const int kind = ldst_kind(size, opc);
    if (kind == -1) return false;
    if (kind == -2) return true;  // PRFM (register): no gadget
    const uint32_t mode = option == 2 ? 3 : option == 3 ? 4 : option == 6 ? 5 : 6;
    const uint32_t rt = bits(insn, 4, 0), rn = bits(insn, 9, 5), rm = bits(insn, 20, 16);
    const uint32_t rts = ldst_is_store(kind) ? rs(rt) : ws(rt);
    t.emit(kLdSt[kind][mode][s], ldst_op(rts, rsp(rn), rs(rm), 0));
    return true;
}

bool emit_ld_lit(Tx& t, uint32_t insn) {
    const uint32_t opc = bits(insn, 31, 30);
    if (opc == 3) return true;  // PRFM (literal): no gadget
    const uint64_t addr = t.pc + uint64_t(sext(bits(insn, 23, 5), 19) * 4);
    t.emit(kLdLit[opc], ws(bits(insn, 4, 0)));
    t.data(addr);
    return true;
}

bool emit_ldst_pair(Tx& t, uint32_t insn) {
    const uint32_t opc = bits(insn, 31, 30), cls = bits(insn, 25, 23), l = bits(insn, 22, 22);
    int kind;
    if (opc == 0) kind = l ? 1 : 0;
    else if (opc == 1 && l) kind = 2;
    else if (opc == 2) kind = l ? 4 : 3;
    else return false;
    const uint32_t scale = (opc == 2) ? 3 : 2;
    const int64_t off = sext(bits(insn, 21, 15), 7) * (int64_t(1) << scale);
    const uint32_t mode = cls == 1 ? 2 : cls == 3 ? 1 : 0;
    const uint32_t rt = bits(insn, 4, 0), rt2 = bits(insn, 14, 10), rn = bits(insn, 9, 5);
    const bool store = l == 0;
    t.emit(kLdStPair[kind][mode],
           ldst_op(store ? rs(rt) : ws(rt), rsp(rn), store ? rs(rt2) : ws(rt2), off));
    return true;
}

bool emit_ordered(Tx& t, uint32_t insn) {
    const uint32_t size = bits(insn, 31, 30), rt = bits(insn, 4, 0), rn = bits(insn, 9, 5);
    uint32_t kind;
    if (bits(insn, 29, 24) == 0x38) kind = 2;  // LDAPR
    else kind = bits(insn, 22, 22) ? 1 : 0;    // LDAR : STLR
    t.emit(kOrdered[kind][size], op3(kind == 0 ? rs(rt) : ws(rt), rsp(rn)));
    return true;
}

bool emit_ordered_off(Tx& t, uint32_t insn) {  // LDAPUR*/STLUR*
    const uint32_t size = bits(insn, 31, 30), opc = bits(insn, 23, 22);
    const int kind = ldst_kind(size, opc);
    if (kind < 0) return false;
    const uint32_t rt = bits(insn, 4, 0), rn = bits(insn, 9, 5);
    const uint32_t rts = ldst_is_store(kind) ? rs(rt) : ws(rt);
    t.emit(kOrderedOff[kind], ldst_op(rts, rsp(rn), 0, sext(bits(insn, 20, 12), 9)));
    return true;
}

// ---- atomics and exclusives ------------------------------------------------------------

bool emit_lse(Tx& t, uint32_t insn) {  // LD<op>, ST<op> (Rt = ZR), SWP
    const uint32_t size = bits(insn, 31, 30), a = bits(insn, 23, 23), r = bits(insn, 22, 22);
    const uint32_t op = bits(insn, 15, 15) ? 8 : bits(insn, 14, 12);
    t.emit(kLse[op][a][r][size],
           op3(ws(bits(insn, 4, 0)), rsp(bits(insn, 9, 5)), rs(bits(insn, 20, 16))));
    return true;
}

bool emit_cas(Tx& t, uint32_t insn) {
    const uint32_t size = bits(insn, 31, 30), l = bits(insn, 22, 22), o0 = bits(insn, 15, 15);
    const uint32_t s = bits(insn, 20, 16), rn = bits(insn, 9, 5), rt = bits(insn, 4, 0);
    t.emit(kCas[l][o0][size], op3(ws(s), rsp(rn), rs(rt), rs(s)));
    return true;
}

bool emit_casp(Tx& t, uint32_t insn) {
    const uint32_t sz = bits(insn, 30, 30), l = bits(insn, 22, 22), o0 = bits(insn, 15, 15);
    const uint32_t s = bits(insn, 20, 16), rn = bits(insn, 9, 5), rt = bits(insn, 4, 0);
    if ((s & 1) || (rt & 1)) return false;  // odd register pairs are UNDEFINED
    const uint64_t o = op3(ws(s), ws(s + 1), rsp(rn), rs(rt)) | (uint64_t(rs(rt + 1)) << 32) |
                       (uint64_t(rs(s)) << 40) | (uint64_t(rs(s + 1)) << 48);
    t.emit(kCasp[l][o0][sz], o);
    return true;
}

bool emit_stxr(Tx& t, uint32_t insn) {
    const uint32_t size = bits(insn, 31, 30), o0 = bits(insn, 15, 15);
    t.emit(kStxr[o0][size],
           op3(ws(bits(insn, 20, 16)), rsp(bits(insn, 9, 5)), rs(bits(insn, 4, 0))));
    return true;
}

bool emit_ldxp(Tx& t, uint32_t insn) {
    const uint32_t sz = bits(insn, 30, 30), o0 = bits(insn, 15, 15);
    t.emit(kLdxp[o0][sz],
           op3(ws(bits(insn, 4, 0)), rsp(bits(insn, 9, 5)), ws(bits(insn, 14, 10))));
    return true;
}

bool emit_stxp(Tx& t, uint32_t insn) {
    const uint32_t sz = bits(insn, 30, 30), o0 = bits(insn, 15, 15);
    t.emit(kStxp[o0][sz], op3(ws(bits(insn, 20, 16)), rsp(bits(insn, 9, 5)),
                              rs(bits(insn, 4, 0)), rs(bits(insn, 14, 10))));
    return true;
}

namespace {

void emit_ldxr_plain(Tx& t, uint32_t insn) {
    t.emit(kLdxr[bits(insn, 15, 15)][bits(insn, 31, 30)],
           op3(ws(bits(insn, 4, 0)), rsp(bits(insn, 9, 5))));
}

// ART's compare-and-swap loop, exactly:
//   L: ld[a]xr Rt, [Xn]; cmp Rt, Re; b.ne F; st[l]xr Ws, Rv, [Xn]; cbnz Ws, L
// becomes one CAS head followed by the unfused entries, which run when the
// head cannot complete the group (TLB miss, misalignment).
bool fuse_casloop(Tx& t, uint32_t insn) {
    const uint32_t size = bits(insn, 31, 30);
    if (size < 2 || bits(insn, 20, 16) != 31 || bits(insn, 14, 10) != 31) return false;
    const uint32_t sf = size == 3;
    const uint32_t rt = bits(insn, 4, 0), rn = bits(insn, 9, 5);
    uint32_t cmp, bne, stx, cbnz;
    if (!t.peek(1, &cmp) || !t.peek(2, &bne) || !t.peek(3, &stx) || !t.peek(4, &cbnz)) return false;
    // cmp Rt, Re (SUBS shifted register, no shift, Rd = ZR, same size)
    if ((cmp & 0x7fe0fc1fu) != 0x6b00001fu || (cmp >> 31) != sf || bits(cmp, 9, 5) != rt)
        return false;
    const uint32_t re = bits(cmp, 20, 16);
    if ((bne & 0xff00001fu) != 0x54000001u) return false;
    const uint64_t fail = t.pc + 8 + uint64_t(sext(bits(bne, 23, 5), 19) * 4);
    // st[l]xr Ws, Rv, [Xn] of the same size and base
    if ((stx & 0x3fe07c00u) != 0x08007c00u || bits(stx, 31, 30) != size || bits(stx, 9, 5) != rn)
        return false;
    const uint32_t s = bits(stx, 20, 16), rv = bits(stx, 4, 0);
    // cbnz Ws, L
    if ((cbnz & 0xff00001fu) != (0x35000000u | s) || sext(bits(cbnz, 23, 5), 19) != -4)
        return false;
    if (rt == 31 || rt == re || rt == rv || rt == rn || s == rn || s == rv) return false;
    const uint32_t acq = bits(insn, 15, 15), rel = bits(stx, 15, 15);
    const uint32_t l = t.link(fail);
    t.note(kCasLoop[acq][rel][sf]);
    t.w.push_back(gaddr(kCasLoop[acq][rel][sf]));
    t.w.push_back(op3(ws(rt), rsp(rn), rs(re), rs(rv)) | (uint64_t(ws(s)) << 32));
    t.data_rec(l, 0);
    const size_t skip_word = t.w.size() - 1;
    const size_t after_head = t.w.size();
    emit_ldxr_plain(t, insn);
    t.next_insn();
    const uint32_t cmp_idx = t.idx;
    emit_addsub_reg(t, cmp);  // fuses with the b.ne, or leaves it for emit_bcond
    if (t.idx == cmp_idx) {
        t.next_insn();
        emit_bcond(t, bne);
    }
    t.next_insn();
    emit_stxr(t, stx);
    t.next_insn();
    emit_cb(t, cbnz);
    t.w[skip_word] = uint64_t(t.w.size() - after_head) * 8;
    return true;
}

}  // namespace

bool emit_ldxr(Tx& t, uint32_t insn) {
    if (fuse_casloop(t, insn)) return true;
    emit_ldxr_plain(t, insn);
    return true;
}

// ---- FP and Advanced SIMD --------------------------------------------------------------

namespace {

const FpInfo* fp_info(const Tx& t) {
    if (!t.form) return nullptr;
    const int i = kFpInfoOf(form_id(t.form));
    return i < 0 ? nullptr : &kFpInfo[i];
}

int fp_find(const FpInfo& fi, uint32_t key) {
    const uint32_t* lo = kFpKeys + fi.first;
    const uint32_t* hi = lo + fi.count;
    const uint32_t* it = std::lower_bound(lo, hi, key);
    return (it != hi && *it == key) ? int(it - kFpKeys) : -1;
}

uint64_t fp_operand(const FpInfo& fi, uint32_t insn) {
    uint64_t op = 0;
    for (const FpRole& r : fi.roles) {
        if (!r.width) continue;
        uint32_t v = (insn >> r.lsb) & ((1u << r.width) - 1);
        if (r.kind == 2) v = rs(v);
        else if (r.kind == 3) v = ws(v);
        else if (r.kind == 4) v = rsp(v);
        op |= uint64_t(v) << (8 * r.byte);
    }
    return op;
}

// VFPExpandImm for an N-bit format.
uint64_t vfp_expand_imm(uint32_t imm8, unsigned n) {
    const unsigned e = n == 16 ? 5 : n == 32 ? 8 : 11;
    const unsigned f = n - e - 1;
    const uint64_t sign = imm8 >> 7, bb = (imm8 >> 6) & 1;
    uint64_t exp = (bb ^ 1) << (e - 1);
    for (unsigned i = 0; i < e - 3; ++i) exp |= bb << (e - 2 - i);
    exp |= (imm8 >> 4) & 3;
    const uint64_t frac = uint64_t(imm8 & 0xf) << (f - 4);
    return (sign << (n - 1)) | (exp << f) | frac;
}

uint64_t rep(uint64_t v, unsigned esize) {
    uint64_t out = 0;
    for (unsigned i = 0; i < 64; i += esize) out |= v << i;
    return out;
}

}  // namespace

bool emit_fp(Tx& t, uint32_t insn) {
    const FpInfo* fi = fp_info(t);
    if (!fi || fi->fam == G_COUNT) return false;
    const int s = fp_find(*fi, insn & ~fi->regmask);
    if (s < 0) return false;
    t.emit(fi->fam, fp_operand(*fi, insn) | (uint64_t(s) << 32));
    return true;
}

bool emit_fccmp(Tx& t, uint32_t insn) {
    const uint32_t ftype = bits(insn, 23, 22), cond = bits(insn, 15, 12), e = bits(insn, 4, 4);
    if (ftype == 2) return false;
    const int fi = kFpInfoOf(e ? F_FCMPE : F_FCMP);
    const int s = fp_find(kFpInfo[fi], 0x1e202000u | (ftype << 22) | (e << 4));
    if (s < 0) return false;
    const uint64_t op = (uint64_t(bits(insn, 9, 5)) << 8) | (uint64_t(bits(insn, 20, 16)) << 16) |
                        (uint64_t(bits(insn, 3, 0)) << 24) | (uint64_t(s) << 32);
    t.emit(cond >= 14 ? G_fp_cmp : kFccmp[cond], op);
    return true;
}

bool emit_fmov_imm(Tx& t, uint32_t insn) {
    const uint32_t ftype = bits(insn, 23, 22);
    if (ftype == 2) return false;
    const unsigned n = ftype == 0 ? 32 : ftype == 1 ? 64 : 16;
    t.emit(G_fp_vset, bits(insn, 4, 0));
    t.data(vfp_expand_imm(bits(insn, 20, 13), n), 0);
    return true;
}

bool emit_fp_modimm(Tx& t, uint32_t insn) {
    const uint32_t q = bits(insn, 30, 30), cmode = bits(insn, 15, 12);
    uint32_t op = bits(insn, 29, 29);
    const uint32_t imm8 = (bits(insn, 18, 16) << 5) | bits(insn, 9, 5), rd = bits(insn, 4, 0);
    if (bits(insn, 11, 11)) {  // FMOV (vector, immediate), half precision
        const uint64_t v = rep(vfp_expand_imm(imm8, 16), 16);
        t.emit(G_fp_vset, rd);
        t.data(v, q ? v : 0);
        return true;
    }
    uint64_t imm;
    bool orr_bic = false;
    switch (cmode >> 1) {
    case 0: case 1: case 2: case 3:
        imm = rep(uint64_t(imm8) << (8 * (cmode >> 1)), 32);
        orr_bic = cmode & 1;
        break;
    case 4: case 5:
        imm = rep(uint64_t(imm8) << (8 * ((cmode >> 1) & 1)), 16);
        orr_bic = cmode & 1;
        break;
    case 6:
        imm = rep((cmode & 1) ? ((uint64_t(imm8) << 16) | 0xffff) : ((uint64_t(imm8) << 8) | 0xff), 32);
        break;
    default:
        if (!(cmode & 1)) {
            if (!op) {
                imm = rep(imm8, 8);
            } else {
                imm = 0;
                for (unsigned i = 0; i < 8; ++i)
                    if (imm8 & (1u << i)) imm |= 0xffull << (8 * i);
            }
            op = 0;  // MOVI (8-bit and 64-bit) are never inverted
        } else if (!op) {
            imm = rep(vfp_expand_imm(imm8, 32), 32);
        } else {
            if (!q) return false;
            imm = vfp_expand_imm(imm8, 64);
            op = 0;
        }
        break;
    }
    if (orr_bic) {
        t.emit(op ? (q ? G_fp_vbic128 : G_fp_vbic64) : (q ? G_fp_vorr128 : G_fp_vorr64), rd);
        t.data(imm, q ? imm : 0);
        return true;
    }
    if (op) imm = ~imm;  // MVNI
    t.emit(G_fp_vset, rd);
    t.data(imm, q ? imm : 0);
    return true;
}

bool emit_vldst(Tx& t, uint32_t insn) {  // FP/SIMD LDR/STR/LDP/STP/LDNP/STNP, literal
    const FormId f = form_id(t.form);
    const uint32_t rt = bits(insn, 4, 0), rn = bits(insn, 9, 5);
    if (f == F_LDR_v_lit) {
        const uint32_t opc = bits(insn, 31, 30);
        if (opc == 3) return false;
        t.emit(kVLdLit[opc], rt);
        t.data(t.pc + uint64_t(sext(bits(insn, 23, 5), 19) * 4));
        return true;
    }
    if (bits(insn, 29, 27) == 5) {  // pairs
        const uint32_t opc = bits(insn, 31, 30), cls = bits(insn, 25, 23), l = bits(insn, 22, 22);
        if (opc == 3) return false;
        const uint32_t size = opc + 2;
        const int64_t off = sext(bits(insn, 21, 15), 7) * (int64_t(1) << size);
        const uint32_t mode = cls == 1 ? 2 : cls == 3 ? 1 : 0;
        t.emit(kVLdStPair[(size - 2) * 2 + l][mode], ldst_op(rt, rsp(rn), bits(insn, 14, 10), off));
        return true;
    }
    const uint32_t size = bits(insn, 31, 30), o1 = bits(insn, 23, 23), l = bits(insn, 22, 22);
    if (o1 && size) return false;
    const uint32_t lg = o1 ? 4 : size;
    const uint32_t kind = lg * 2 + l;
    if (bits(insn, 24, 24)) {  // unsigned scaled offset
        t.emit(kVLdSt[kind][0][0], ldst_op(rt, rsp(rn), 0, int64_t(bits(insn, 21, 10)) << lg));
        return true;
    }
    if (bits(insn, 21, 21)) {  // register offset
        const uint32_t option = bits(insn, 15, 13);
        if (!(option & 2)) return false;
        const uint32_t mode = option == 2 ? 3 : option == 3 ? 4 : option == 6 ? 5 : 6;
        t.emit(kVLdSt[kind][mode][bits(insn, 12, 12)], ldst_op(rt, rsp(rn), rs(bits(insn, 20, 16)), 0));
        return true;
    }
    const uint32_t m = bits(insn, 11, 10);
    if (m == 2) return false;
    const uint32_t mode = m == 1 ? 2 : m == 3 ? 1 : 0;
    t.emit(kVLdSt[kind][mode][0], ldst_op(rt, rsp(rn), 0, sext(bits(insn, 20, 12), 9)));
    return true;
}

bool emit_vstruct(Tx& t, uint32_t insn) {  // LD1-LD4/ST1-ST4, LD1R-LD4R
    const FpInfo* fi = fp_info(t);
    if (!fi) return false;
    const int s = fp_find(*fi, insn & ~fi->regmask);
    if (s < 0) return false;
    const uint32_t q = bits(insn, 30, 30), size = bits(insn, 11, 10), l = bits(insn, 22, 22);
    uint32_t k, bytes;
    if (!bits(insn, 24, 24)) {  // multiple structures
        k = fi->nregs;
        bytes = k * (q ? 16 : 8);
    } else {
        const uint32_t opc = bits(insn, 15, 13);
        k = (((opc & 1) << 1) | bits(insn, 21, 21)) + 1;
        const uint32_t esize = (opc >> 1) == 0 ? 1 : (opc >> 1) == 1 ? 2
                               : (opc >> 1) == 2 ? ((size & 1) ? 8 : 4) : (1u << size);
        bytes = k * esize;
    }
    const uint32_t rm = bits(insn, 20, 16);
    const uint32_t wb = !bits(insn, 23, 23) ? 0 : rm == 31 ? 1 : 2;
    const uint64_t op = uint64_t(bits(insn, 4, 0)) | (uint64_t(rsp(bits(insn, 9, 5))) << 8) |
                        (uint64_t(wb == 2 ? rs(rm) : 0) << 16) | (uint64_t(bytes - 1) << 24) |
                        (uint64_t(s) << 32);
    t.emit(kVStruct[l][k - 1][wb], op);
    return true;
}

// ---- block construction --------------------------------------------------------------

namespace {

// What the SP alignment rules need of a form, worked out once from the
// table (names and fields) so that a translation compares no strings.
struct SpInfo {
    enum Kind : uint8_t { kNone, kAddSubImm, kSpDst };
    bool access = false;  // a load, store, exclusive or atomic (not a prefetch)
    bool ldst = false;    // class ldst or fpldst
    bool fp = false;      // class fpldst
    bool wb = false;      // a pre- or post-index form
    Kind dst = kNone;     // how a write of register 31 by rd is SP
    int8_t rn = -1, rd = -1, imm9 = -1, imm7 = -1, imm12 = -1, sh = -1;  // field lsbs
};

const SpInfo& sp_info(const FormDesc* f) {
    static const std::vector<SpInfo> table = [] {
        std::vector<SpInfo> t(F_COUNT);
        for (uint32_t i = 0; i < F_COUNT; ++i) {
            const FormDesc& d = kForms[i];
            SpInfo& x = t[i];
            for (uint16_t k = 0; k < d.nfields; ++k) {
                const FieldDesc& fd = kFormFields[d.field0 + k];
                const auto is = [&](const char* n, unsigned w) { return !std::strcmp(fd.name, n) && fd.width == w; };
                if (is("rn", 5)) x.rn = int8_t(fd.lsb);
                if (is("rd", 5)) x.rd = int8_t(fd.lsb);
                if (is("imm9", 9)) x.imm9 = int8_t(fd.lsb);
                if (is("imm7", 7)) x.imm7 = int8_t(fd.lsb);
                if (is("imm12", 12)) x.imm12 = int8_t(fd.lsb);
                if (is("sh", 1)) x.sh = int8_t(fd.lsb);
            }
            x.ldst = !std::strcmp(d.cls, "ldst") || !std::strcmp(d.cls, "fpldst");
            x.fp = !std::strcmp(d.cls, "fpldst");
            x.access = (x.ldst || !std::strcmp(d.cls, "atomic")) && std::strncmp(d.name, "PRF", 3) != 0;
            const size_t n = std::strlen(d.name);
            x.wb = (n > 4 && !std::strcmp(d.name + n - 4, "_pre")) || (n > 5 && !std::strcmp(d.name + n - 5, "_post"));
            if (!std::strcmp(d.name, "ADD_imm") || !std::strcmp(d.name, "SUB_imm"))
                x.dst = SpInfo::kAddSubImm;
            else if (!std::strcmp(d.name, "AND_imm") || !std::strcmp(d.name, "ORR_imm") ||
                     !std::strcmp(d.name, "EOR_imm") || !std::strcmp(d.name, "ADD_ext") ||
                     !std::strcmp(d.name, "SUB_ext"))
                x.dst = SpInfo::kSpDst;
        }
        return t;
    }();
    return table[form_id(f)];
}

inline uint32_t field_at(uint32_t insn, int lsb, unsigned width) { return (insn >> lsb) & ((1u << width) - 1); }
inline int64_t sext_at(uint32_t insn, int lsb, unsigned width) {
    const uint64_t v = field_at(insn, lsb, width), m = 1ull << (width - 1);
    return int64_t((v ^ m) - m);
}

// The gadget of a load or store with SP as its base (immediate offset,
// pre- or post-index): SP's displacement baked in, with SP's alignment check
// folded in (check) or not; G_COUNT for gadgets without such a variant.
Gid sp_variant(Gid g, bool check) {
    static const std::vector<std::pair<Gid, Gid>> table = [] {
        std::vector<std::pair<Gid, Gid>> t(G_COUNT, {G_COUNT, G_COUNT});
        for (size_t k = 0; k < std::size(kLdSt); ++k)
            for (size_t m = 0; m < 3; ++m) t[kLdSt[k][m][0]] = {kLdStSp[k][m], kLdStSpC[k][m]};
        for (size_t k = 0; k < std::size(kLdStPair); ++k)
            for (size_t m = 0; m < 3; ++m) t[kLdStPair[k][m]] = {kLdStPairSp[k][m], kLdStPairSpC[k][m]};
        for (size_t k = 0; k < std::size(kVLdSt); ++k)
            for (size_t m = 0; m < 3; ++m) t[kVLdSt[k][m][0]] = {kVLdStSp[k][m], kVLdStSpC[k][m]};
        for (size_t k = 0; k < std::size(kVLdStPair); ++k)
            for (size_t m = 0; m < 3; ++m) t[kVLdStPair[k][m]] = {kVLdStPairSp[k][m], kVLdStPairSpC[k][m]};
        return t;
    }();
    return check ? table[g].second : table[g].first;
}

// Result forwarding (gen/gen_gadgets.py): which gadgets leave their result
// in x19, and the variant of a gadget that takes the source in operand byte
// fwd_byte from x19.
struct FwdInfo {
    bool producer[G_COUNT] = {};
    Gid variant[G_COUNT];
    uint8_t byte[G_COUNT] = {};
    FwdInfo() {
        for (Gid& g : variant) g = G_COUNT;
        for (Gid g : kFwdProducers) producer[g] = true;
        for (const auto& v : kFwdVariants) {
            variant[v.g] = v.f;
            byte[v.g] = v.byte;
        }
    }
};
const FwdInfo& fwd_info() {
    static const FwdInfo info;
    return info;
}

// Pair gadgets (gen/gen_gadgets.py): the gadget that runs the entries of a
// and b one after the other, or G_COUNT.
struct PairInfo {
    uint16_t first[G_COUNT + 1] = {};  // pairs whose first gadget is g: [first[g], first[g + 1])
    Gid second[std::size(kPairs)];
    Gid pairg[std::size(kPairs)];
    PairInfo() {
        uint32_t n[G_COUNT] = {};
        for (const auto& x : kPairs)
            if (x.a != G_COUNT) n[x.a]++;
        for (uint32_t g = 0; g < G_COUNT; ++g) first[g + 1] = uint16_t(first[g] + n[g]);
        uint16_t fill[G_COUNT];
        for (uint32_t g = 0; g < G_COUNT; ++g) fill[g] = first[g];
        for (const auto& x : kPairs)
            if (x.a != G_COUNT) {
                second[fill[x.a]] = x.b;
                pairg[fill[x.a]++] = x.p;
            }
    }
    Gid pair(Gid a, Gid b) const {
        for (uint32_t i = first[a]; i < first[a + 1]; ++i)
            if (second[i] == b) return pairg[i];
        return G_COUNT;
    }
};
const PairInfo& pair_info() {
    static const PairInfo info;
    return info;
}

// A load, store, exclusive or atomic with SP as its base checks SP's
// alignment first (SCTLR_EL1.SA0, which Linux sets); prefetches do not.
bool checks_sp_alignment(const FormDesc* f, uint32_t insn) {
    const SpInfo& x = sp_info(f);
    return x.access && x.rn >= 0 && field_at(insn, x.rn, 5) == 31;
}

// Whether insn may leave SP misaligned when it was 16-byte aligned: a write
// to SP other than SP plus or minus a multiple of 16 (an alignment check
// once per block then covers the accesses that follow).
bool may_misalign_sp(const FormDesc* f, uint32_t insn) {
    if (!f) return true;
    const SpInfo& x = sp_info(f);
    if (x.ldst) {
        // writeback to SP by an immediate: pre- and post-index forms
        if (!x.wb || x.rn < 0 || field_at(insn, x.rn, 5) != 31) return false;
        if (x.imm9 >= 0) return (sext_at(insn, x.imm9, 9) & 15) != 0;
        if (x.imm7 >= 0) {
            const uint32_t opc = insn >> 30;
            const int64_t scale = x.fp ? (4 << opc) : (opc == 2 ? 8 : 4);
            return ((sext_at(insn, x.imm7, 7) * scale) & 15) != 0;
        }
        return true;  // structure post-index
    }
    if (x.rd < 0 || field_at(insn, x.rd, 5) != 31) return false;
    // Forms whose register 31 destination is SP; the others write XZR.
    if (x.dst == SpInfo::kAddSubImm) {
        const uint64_t imm = uint64_t(field_at(insn, x.imm12, 12)) << (field_at(insn, x.sh, 1) * 12);
        return !((insn >> 31) && field_at(insn, x.rn, 5) == 31 && (imm & 15) == 0);
    }
    return x.dst == SpInfo::kSpDst;
}

}  // namespace

Block* translate_block(van_engine* e, van_aspace* as, van_cpu* c, uint64_t pc, van_exit* exit,
                       uint32_t max_insns, bool head, const van_page* code, uint64_t mode, bool region) {
    *exit = {};
    if (pc & 3) {
        exit->kind = VAN_EXIT_PC_ALIGNMENT;
        exit->pc = exit->fault_addr = pc;
        exit->access = VAN_ACCESS_EXEC;
        exit->esr = esr_ec(kEcPcAlign);
        return nullptr;
    }
    const uint64_t pagebase = pc & kPageMask;
    van_page pg{};
    uint32_t fault = 0;
    if (code) {
        pg = *code;
    } else if (!as || as->ops.translate(as->ctx, pagebase, VAN_ACCESS_EXEC, &pg) != 0 || !pg.host) {
        fault = VAN_FAULT_TRANSLATION;
    } else if (!(pg.prot & VAN_PROT_EXEC)) {
        fault = VAN_FAULT_PERMISSION;
    }
    if (fault) {
        exit->kind = VAN_EXIT_PAGE_FAULT;
        exit->pc = exit->fault_addr = pc;
        exit->access = VAN_ACCESS_EXEC;
        exit->fault = fault;
        exit->esr = esr_ec(kEcIabt) |
                    (fault == VAN_FAULT_TRANSLATION ? kFscTranslationL3 : kFscPermissionL3);
        return nullptr;
    }

    // Read before the code: a later invalidation of the page changes it.
    const uint64_t code_gen =
        e->code_gen[code_bucket(reinterpret_cast<uintptr_t>(pg.host))].load(std::memory_order_acquire);
    VAN_TEST_POINT(kCodeGenRead, c, pc);
    // Native units: the unit of the code's frame. A block whose first word
    // it covers is a head block; an exit block ends before the next word it
    // covers.
    uint64_t rgn_gen = e->rgn_gen.load(std::memory_order_acquire);
    const UnitRec* unit = nullptr;
    if (region && (mode == kModeExit || (mode == 0 && head)))
        unit = rgn_match(e, c, pg.host, code_gen, &rgn_gen);
    const uint32_t word0 = uint32_t((pc & ~kPageMask) >> 2);
    const bool rgn_head = mode == 0 && head && unit && unit->u.entries[word0] != 0;
    Tx t;
    t.e = e;
    t.as = as;
    t.start_pc = pc;
    t.page = static_cast<const uint8_t*>(pg.host);
    t.max_insns = max_insns ? max_insns : e->cfg.max_block_insns;
    t.pc = pc;
    t.stop = mode == kModeExit && unit ? unit->u.entries : nullptr;
    // The vCPU's buffers, with the capacity of earlier translations: a
    // translation allocates only its block
    if (c) {
        t.w.swap(c->tx_w);
        t.slot_start.swap(c->tx_slot_start);
        t.recs.swap(c->tx_recs);
        t.fixes.swap(c->tx_fixes);
        t.gpos.swap(c->tx_gpos);
        t.gpos.clear();
        t.w.clear();
        t.slot_start.clear();
        t.recs.clear();
        t.fixes.clear();
    }
    t.w.reserve(64);
    bool sp_checked = false;  // SP checked in this block and kept aligned since
    const FwdInfo& fwd = fwd_info();
    int prev_dst = -1;  // the slot (x0-x30) the previous instruction's gadget left in x19, or -1
    while (!t.ended && t.idx < t.max_insns) {
        if (t.idx > 0 && (t.pc & ~kPageMask) == 0) break;  // next page
        if (t.idx > 0 && t.stop && t.stop[(t.pc & ~kPageMask) >> 2]) break;  // the unit resumes here
        const uint32_t insn = t.fetch(t.pc);
        t.slot_start.push_back(uint16_t(t.w.size()));
        const FormDesc* f = decode(insn);
        const size_t w0 = t.w.size(), r0 = t.recs.size(), x0 = t.fixes.size();
        const uint64_t pc0 = t.pc;
        const uint32_t idx0 = t.idx;
        const size_t s0 = t.slot_start.size();
        t.form = f;
        const bool sp_access = f && f->status == FormStatus::Impl && checks_sp_alignment(f, insn);
        const bool sp_check = sp_access && !sp_checked;
        if (sp_check) {
            t.emit(G_sp_check, t.pc);
            sp_checked = true;
        }
        const size_t at = t.w.size();  // the instruction's own first word
        const uint32_t nemit0 = t.nemit;
        t.first_at = SIZE_MAX;
        const bool emitted = f && f->emit(t, insn);
        // the instruction's one gadget (data words may follow it), if it has one
        Gid one = emitted && t.idx == idx0 && t.nemit == nemit0 + 1 && t.last_at == at ? t.last_gid : G_COUNT;
        size_t one_at = at;
        if (one != G_COUNT && sp_access && t.w.size() == at + 2 && t.fixes.size() == x0) {
            // one plain load or store through SP: its SP gadget, which
            // takes over the alignment check
            const Gid v = sp_variant(one, sp_check);
            if (v != G_COUNT) {
                t.w[w0] = gaddr(v);
                t.w[w0 + 1] = t.w[at + 1];
                t.w.resize(w0 + 2);
                if (at != w0) t.gpos.pop_back();  // the sp_check entry takes the access
                t.gpos.back() = {uint32_t(w0), v};
                one = v;
                one_at = w0;
            }
        }
        // Its first gadget takes its source from x19 when that source is
        // what the instruction before left there; then its own result
        if (emitted && prev_dst >= 0 && t.first_at == at && one_at == at) {
            const Gid g = t.first_gid;
            // the operand, or the low bits of one a record's address fills in
            uint64_t op = t.w[at + 1];
            for (size_t k = x0; k < t.fixes.size(); ++k)
                if (t.fixes[k].word == at + 1) op = t.fixes[k].low;
            if (fwd.variant[g] != G_COUNT && ((op >> (8 * fwd.byte[g])) & 0xff) == uint64_t(prev_dst)) {
                t.w[at] = gaddr(fwd.variant[g]);
                for (size_t k = t.gpos.size(); k-- > 0;)
                    if (t.gpos[k].at == at) {
                        t.gpos[k].g = fwd.variant[g];
                        break;
                    }
                if (one == g) one = fwd.variant[g];
            }
        }
        prev_dst = -1;
        if (one != G_COUNT && fwd.producer[one]) {
            const uint32_t d = uint32_t(t.w[one_at + 1] & 0xff);
            if (d < 31) prev_dst = int(d);
        }
        if (!emitted) {
            t.w.resize(w0);
            while (!t.gpos.empty() && t.gpos.back().at >= w0) t.gpos.pop_back();
            t.recs.resize(r0);
            t.fixes.resize(x0);
            t.pc = pc0;
            t.idx = idx0;
            t.slot_start.resize(s0);
            t.ended = false;
            t.exit_insn(VAN_EXIT_UNDEFINED, 0, insn);
        }
        // every instruction the emitter consumed (fusions take several)
        for (uint64_t p = pc0; sp_checked && p <= t.pc; p += 4) {
            const uint32_t w = p == pc0 ? insn : t.fetch(p);
            if (may_misalign_sp(p == pc0 ? f : decode(w), w)) sp_checked = false;
        }
        t.pc += 4;
        t.idx += 1;
    }
    if (!t.ended) t.goto_pc(t.pc);
    // Adjacent entries that a pair gadget runs at once, left to right
    // (single-step blocks keep one entry per gadget).
    if (t.max_insns > 1) {
        const PairInfo& pi = pair_info();
        for (size_t k = 0; k + 1 < t.gpos.size(); ++k) {
            const Gid p = pi.pair(t.gpos[k].g, t.gpos[k + 1].g);
            if (p == G_COUNT) continue;
            t.w[t.gpos[k].at] = gaddr(p);
            ++k;
        }
    }

    // Head: the block's entry counter, then its precompiled code (whose
    // fallback is the stream behind it). Inserted in front of the stream.
    // A head block of a unit keeps only its extent (ninsn, the profile key):
    // its stream is the counter and rgn_enter, whose data the publication
    // binds; every exit of the unit continues in exit blocks.
    BlockHead bh;
    uint32_t rgn_word = 0;
    if (rgn_head) {
        if (e->profile) {
            block_head(e, as, pc, t.code, t.idx, &bh);
            bh.pre = nullptr;  // precompiled code is not consulted for a unit's page
            bh.fn = nullptr;
        }
        t.w.clear();
        t.recs.clear();
        t.fixes.clear();
        t.gpos.clear();
        t.slot_start.assign(1, 0);
        if (bh.prof) {
            t.w.push_back(gaddr(G_count));
            t.w.push_back(reinterpret_cast<uint64_t>(&bh.prof->count));
        }
        const bool state_map = e->rgn_map.load(std::memory_order_acquire) == int(VAN_UNIT_MAP_STATE);
        t.w.push_back(gaddr(state_map ? G_rgn_enter_s : G_rgn_enter));
        t.w.push_back(reinterpret_cast<uint64_t>(static_cast<const uint8_t*>(unit->u.code) +
                                                 4 * ptrdiff_t(unit->u.entries[word0])));
        rgn_word = uint32_t(t.w.size());
        t.w.push_back(0);  // the binding
        t.w.push_back(t.idx);
    } else if (head) {
        block_head(e, as, pc, t.code, t.idx, &bh);
        uint64_t hw[6];
        uint32_t nh = 0;
        if (bh.prof) {
            hw[nh++] = gaddr(G_count);
            hw[nh++] = reinterpret_cast<uint64_t>(&bh.prof->count);
        }
        if (bh.fn) {
            hw[nh++] = gaddr(G_pre_call);
            hw[nh++] = reinterpret_cast<uint64_t>(bh.fn);
            hw[nh++] = reinterpret_cast<uint64_t>(bh.ctx);
            hw[nh++] = pc;
        }
        if (nh) {
            t.w.insert(t.w.begin(), hw, hw + nh);
            for (uint16_t& s : t.slot_start) s = uint16_t(s + nh);
            for (Tx::Fix& f : t.fixes) f.word += nh;
        }
    }

    // One allocation: [Block][pad][Block*][stream][records][exits][slot_start]
    size_t rec_bytes = 0;
    uint32_t nexits = 0;
    for (Tx::Rec& r : t.recs) {
        r.off = uint32_t(rec_bytes);
        rec_bytes += r.kind == Tx::kLink ? kRecLinkSize : r.kind == Tx::kBl ? kRecBlSize : kRecBlrSize;
        nexits += r.kind != Tx::kBlr;
    }
    const size_t head_bytes = (sizeof(Block) + 15) & ~size_t(15);
    const size_t stream_bytes = (t.w.size() * 8 + 15) & ~size_t(15);
    const size_t recs_at = head_bytes + 16 + stream_bytes;
    const size_t exits_at = recs_at + rec_bytes;
    const size_t slots_at = exits_at + nexits * sizeof(Link*);
    const size_t rrecs_at = (slots_at + t.slot_start.size() * sizeof(uint16_t) + 7) & ~size_t(7);
    const size_t rfix_at = rrecs_at + t.recs.size() * sizeof(RelRec);
    const size_t total = (rfix_at + t.fixes.size() * sizeof(RelFix) + 63) & ~size_t(63);
    auto* mem = static_cast<uint8_t*>(std::aligned_alloc(64, total));
    if (!mem) out_of_memory("translated block");
    std::memset(mem + recs_at, 0, rec_bytes);
    auto* b = new (mem) Block;
    b->pc = pc;
    b->key = pc;
    b->ninsn = t.idx;
    b->as = as;
    b->host_page = reinterpret_cast<uintptr_t>(pg.host);
    b->code_gen = code_gen;
    b->bytes = uint32_t(total);
    b->stream = reinterpret_cast<uint64_t*>(mem + head_bytes + 16);
    b->nwords = uint32_t(t.w.size());
    b->stream[-1] = reinterpret_cast<uint64_t>(b);
    std::memcpy(b->stream, t.w.data(), t.w.size() * 8);
    uint8_t* recs = mem + recs_at;
    b->exits = reinterpret_cast<Link**>(mem + exits_at);
    auto init_link = [&](Link* l, uint64_t target) {
        l->gadget = kGadgetAddr[G_unresolved];
        l->op = reinterpret_cast<const uint64_t*>(&l->self);
        l->target_pc = target;
        l->self = l;
        l->ninsn = 0;
        l->owner = b;
        b->exits[b->nexits++] = l;
    };
    for (const Tx::Rec& r : t.recs) {
        uint8_t* p = recs + r.off;
        if (r.kind == Tx::kLink) {
            init_link(reinterpret_cast<Link*>(p), r.pc);
        } else if (r.kind == Tx::kBl) {
            auto* bl = reinterpret_cast<BlRec*>(p);
            bl->ret_pc = r.pc;
            bl->ret_link = reinterpret_cast<Link*>(recs + t.recs[r.ret].off);
            init_link(&bl->target, r.a);
        } else {
            auto* blr = reinterpret_cast<BlrRec*>(p);
            blr->ret_pc = r.pc;
            blr->ret_link = reinterpret_cast<Link*>(recs + t.recs[r.ret].off);
            blr->rn = r.a;
        }
    }
    for (const Tx::Fix& f : t.fixes) {
        const uint64_t addr = reinterpret_cast<uint64_t>(recs + t.recs[f.rec].off);
        b->stream[f.word] = (addr << f.shift) | f.low;
    }
    auto* slots = reinterpret_cast<uint16_t*>(mem + slots_at);
    std::memcpy(slots, t.slot_start.data(), t.slot_start.size() * sizeof(uint16_t));
    b->slot_start = slots;
    b->nslots = uint32_t(t.slot_start.size());
    b->recs = recs;
    auto* rrecs = reinterpret_cast<RelRec*>(mem + rrecs_at);
    for (size_t i = 0; i < t.recs.size(); ++i) {
        const Tx::Rec& r = t.recs[i];
        rrecs[i] = {r.off, r.kind == Tx::kLink ? 0 : t.recs[r.ret].off, uint8_t(r.kind)};
    }
    auto* rfix = reinterpret_cast<RelFix*>(mem + rfix_at);
    for (size_t i = 0; i < t.fixes.size(); ++i)
        rfix[i] = {t.fixes[i].word, t.recs[t.fixes[i].rec].off, uint8_t(t.fixes[i].shift)};
    b->rel_recs = rrecs;
    b->rel_fixes = rfix;
    b->nrecs = uint32_t(t.recs.size());
    b->nfixes = uint32_t(t.fixes.size());
    if (bh.fn) {
        b->pre = bh.pre;
        b->pre_gen = bh.pre_gen;
    }
    b->rgn_unit = rgn_head ? unit : nullptr;
    b->rgn_word = rgn_word;
    b->rgn_gen = rgn_gen;
    Link& s = b->self;
    s.gadget = reinterpret_cast<const void*>(b->stream[0]);
    s.op = &b->stream[1];
    s.target_pc = pc;
    s.self = &s;
    s.ninsn = b->ninsn;
    s.owner = b;
    s.target = b;
    if (c) {
        c->stats.blocks_translated++;
        c->stats.insns_translated += b->ninsn;
        if (b->pre) c->stats.blocks_precompiled++;
        t.w.swap(c->tx_w);
        t.slot_start.swap(c->tx_slot_start);
        t.recs.swap(c->tx_recs);
        t.fixes.swap(c->tx_fixes);
        t.gpos.swap(c->tx_gpos);
    }
    return b;
}

Block* clone_block(van_aspace* as, van_cpu* c, const Block* src, uint64_t code_gen) {
    auto* mem = static_cast<uint8_t*>(std::aligned_alloc(64, src->bytes));
    if (!mem) out_of_memory("translated block");
    std::memcpy(mem, src, src->bytes);
    const auto* base = reinterpret_cast<const uint8_t*>(src);
    auto rel = [&](const void* p) { return mem + (static_cast<const uint8_t*>(p) - base); };
    auto* b = reinterpret_cast<Block*>(mem);
    b->dead = false;
    b->verify = false;
    b->tmpl = false;
    b->retire_gen = 0;
    b->as = as;
    b->rgn = nullptr;  // a head block is bound in its own space at publication
    b->code_gen = code_gen;
    b->in_head = nullptr;
    b->stream = reinterpret_cast<uint64_t*>(rel(src->stream));
    b->stream[-1] = reinterpret_cast<uint64_t>(b);
    b->exits = reinterpret_cast<Link**>(rel(src->exits));
    b->slot_start = reinterpret_cast<const uint16_t*>(rel(src->slot_start));
    b->recs = rel(src->recs);
    b->rel_recs = reinterpret_cast<const RelRec*>(rel(src->rel_recs));
    b->rel_fixes = reinterpret_cast<const RelFix*>(rel(src->rel_fixes));
    b->nexits = 0;
    auto init_link = [&](Link* l) {
        const uint64_t target = l->target_pc;
        std::memset(static_cast<void*>(l), 0, sizeof(Link));
        l->gadget = kGadgetAddr[G_unresolved];
        l->op = reinterpret_cast<const uint64_t*>(&l->self);
        l->target_pc = target;
        l->self = l;
        l->owner = b;
        b->exits[b->nexits++] = l;
    };
    for (uint32_t i = 0; i < b->nrecs; ++i) {
        const RelRec& r = b->rel_recs[i];
        uint8_t* p = b->recs + r.off;
        if (r.kind == Tx::kLink) {
            init_link(reinterpret_cast<Link*>(p));
        } else if (r.kind == Tx::kBl) {
            auto* bl = reinterpret_cast<BlRec*>(p);
            bl->ret_link = reinterpret_cast<Link*>(b->recs + r.ret_off);
            init_link(&bl->target);
        } else {
            reinterpret_cast<BlrRec*>(p)->ret_link = reinterpret_cast<Link*>(b->recs + r.ret_off);
        }
    }
    for (uint32_t i = 0; i < b->nfixes; ++i) {
        const RelFix& f = b->rel_fixes[i];
        const uint64_t low = f.shift ? b->stream[f.word] & ((uint64_t(1) << f.shift) - 1) : 0;
        b->stream[f.word] = (reinterpret_cast<uint64_t>(b->recs + f.rec_off) << f.shift) | low;
    }
    Link& s = b->self;
    std::memset(static_cast<void*>(&s), 0, sizeof(Link));
    s.gadget = reinterpret_cast<const void*>(b->stream[0]);
    s.op = &b->stream[1];
    s.target_pc = b->pc;
    s.self = &s;
    s.ninsn = b->ninsn;
    s.owner = b;
    s.target = b;
    if (c) {
        c->stats.blocks_cloned++;
        if (b->pre) c->stats.blocks_precompiled++;
    }
    return b;
}

void free_block(Block* b) {
    static_assert(std::is_trivially_destructible_v<Block>);
    std::free(b);
}

uint64_t pc_of(const uint64_t* block_stream, const uint64_t* cursor) {
    const Block* b = block_of_stream(block_stream);
    const size_t word = size_t((cursor - 2) - block_stream);
    size_t lo = 0, hi = b->nslots;
    while (hi - lo > 1) {  // last instruction whose first word <= word
        const size_t mid = (lo + hi) / 2;
        if (b->slot_start[mid] <= word) lo = mid;
        else hi = mid;
    }
    return b->pc + 4 * lo;
}

}  // namespace van
