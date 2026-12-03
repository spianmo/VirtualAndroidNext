// SPDX-License-Identifier: GPL-2.0-or-later
//
// A64 host encoder (a64enc.h). Encodings follow the Arm architecture's
// instruction formats (Arm ARM C4); engine/codegen/tests round-trips them
// through the engine's decoder and llvm-objdump.
#include "a64enc.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>

namespace van::cg {

Reg R(uint32_t n) {
    if (n == 18 || n > 31) {
        std::fprintf(stderr, "van_codegen: host register %u refused\n", n);
        std::abort();
    }
    return Reg(n);
}

bool encode_bitmask(uint64_t imm, bool sf, uint32_t* nrs) {
    if (!sf) {
        imm &= 0xffffffffull;
        imm |= imm << 32;
    }
    if (imm == 0 || imm == ~0ull) return false;
    // element size: the smallest power of two the pattern repeats with
    uint32_t size = 64;
    while (size > 2) {
        const uint32_t half = size / 2;
        const uint64_t mask = (1ull << half) - 1;
        if ((imm & mask) != ((imm >> half) & mask)) break;
        size = half;
    }
    const uint64_t emask = size == 64 ? ~0ull : ((1ull << size) - 1);
    const uint64_t e = imm & emask;
    // rotate right until the ones are at the bottom: e = ror(ones, r)
    uint32_t ones = 0;
    for (uint32_t i = 0; i < size; ++i) ones += (e >> i) & 1;
    const uint64_t pattern = ones == 64 ? ~0ull : ((1ull << ones) - 1);
    for (uint32_t r = 0; r < size; ++r) {
        // rotate pattern right by r within size bits
        const uint64_t rot = r == 0 ? pattern : (((pattern >> r) | (pattern << (size - r))) & emask);
        if (rot == e) {
            const uint32_t n = size == 64 ? 1 : 0;
            uint32_t imms = (ones - 1);
            switch (size) {
            case 32: imms |= 0x00; break;
            case 16: imms |= 0x20; break;
            case 8: imms |= 0x30; break;
            case 4: imms |= 0x38; break;
            case 2: imms |= 0x3c; break;
            default: break;
            }
            if (!sf && n) return false;
            *nrs = (n << 12) | (r << 6) | imms;
            return true;
        }
    }
    return false;
}

Asm::Asm() { labels_.reserve(256); }

Label Asm::label() {
    labels_.push_back({});
    return Label{uint32_t(labels_.size() - 1)};
}

void Asm::bind(Label l) {
    if (!l.valid() || labels_[l.id].sec != kNone) std::abort();
    labels_[l.id] = {uint8_t(sec_), here()};
}

void Asm::fix(FixKind k, Label l, uint32_t w) {
    if (!l.valid()) std::abort();
    fixes_.push_back({uint8_t(sec_), k, here(), l.id});
    word(w);
}

void Asm::renamed(uint32_t insn, std::initializer_list<Field> fields) {
    for (const Field& f : fields) insn = (insn & ~(31u << f.lsb)) | (f.r.n() << f.lsb);
    word(insn);
}

void Asm::renamed_v(uint32_t insn, std::initializer_list<Field> gpr,
                    std::initializer_list<std::pair<uint32_t, uint32_t>> vfields) {
    for (const auto& v : vfields) insn = (insn & ~(31u << v.first)) | ((v.second & 31) << v.first);
    renamed(insn, gpr);
}

// ---- data processing ----

namespace {
inline uint32_t sfb(bool sf) { return sf ? 1u << 31 : 0; }
}  // namespace

void Asm::add_imm(bool sf, Reg rd, Reg rn, uint32_t imm12, bool lsl12, bool s) {
    if (imm12 > 0xfff) std::abort();
    word(sfb(sf) | 0x11000000u | (uint32_t(s) << 29) | (uint32_t(lsl12) << 22) | (imm12 << 10) |
         (rn.n() << 5) | rd.n());
}
void Asm::sub_imm(bool sf, Reg rd, Reg rn, uint32_t imm12, bool lsl12, bool s) {
    if (imm12 > 0xfff) std::abort();
    word(sfb(sf) | 0x51000000u | (uint32_t(s) << 29) | (uint32_t(lsl12) << 22) | (imm12 << 10) |
         (rn.n() << 5) | rd.n());
}
void Asm::add_any(Reg rd, Reg rn, int64_t imm, Reg tmp) {
    const uint64_t mag = imm < 0 ? uint64_t(-imm) : uint64_t(imm);
    if (mag < (1ull << 24)) {
        const uint32_t lo = uint32_t(mag & 0xfff), hi = uint32_t(mag >> 12);
        Reg src = rn;
        if (hi) {
            if (imm < 0) sub_imm(true, rd, src, hi, true);
            else add_imm(true, rd, src, hi, true);
            src = rd;
        }
        if (lo || !hi) {
            if (imm < 0) sub_imm(true, rd, src, lo);
            else add_imm(true, rd, src, lo);
        }
        return;
    }
    mov_imm(tmp, uint64_t(imm));
    add_reg(true, rd, rn, tmp);
}
void Asm::add_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh, uint32_t amt) {
    word(sfb(sf) | 0x0B000000u | (uint32_t(sh) << 22) | (rm.n() << 16) | (amt << 10) | (rn.n() << 5) | rd.n());
}
void Asm::sub_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh, uint32_t amt) {
    word(sfb(sf) | 0x4B000000u | (uint32_t(sh) << 22) | (rm.n() << 16) | (amt << 10) | (rn.n() << 5) | rd.n());
}
void Asm::add_ext(Reg rd, Reg rn, Reg rm, Ext ext, uint32_t amt) {
    if (amt > 4) std::abort();
    word(0x8B200000u | (rm.n() << 16) | (uint32_t(ext) << 13) | (amt << 10) | (rn.n() << 5) | rd.n());
}
bool Asm::and_imm(bool sf, Reg rd, Reg rn, uint64_t imm) {
    uint32_t nrs;
    if (!encode_bitmask(imm, sf, &nrs)) return false;
    word(sfb(sf) | 0x12000000u | (nrs << 10) | (rn.n() << 5) | rd.n());
    return true;
}
bool Asm::eor_imm(bool sf, Reg rd, Reg rn, uint64_t imm) {
    uint32_t nrs;
    if (!encode_bitmask(imm, sf, &nrs)) return false;
    word(sfb(sf) | 0x52000000u | (nrs << 10) | (rn.n() << 5) | rd.n());
    return true;
}
void Asm::and_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh, uint32_t amt) {
    word(sfb(sf) | 0x0A000000u | (uint32_t(sh) << 22) | (rm.n() << 16) | (amt << 10) | (rn.n() << 5) | rd.n());
}
void Asm::orr_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh, uint32_t amt) {
    word(sfb(sf) | 0x2A000000u | (uint32_t(sh) << 22) | (rm.n() << 16) | (amt << 10) | (rn.n() << 5) | rd.n());
}
void Asm::eor_reg(bool sf, Reg rd, Reg rn, Reg rm, Shift sh, uint32_t amt) {
    word(sfb(sf) | 0x4A000000u | (uint32_t(sh) << 22) | (rm.n() << 16) | (amt << 10) | (rn.n() << 5) | rd.n());
}
void Asm::bic_reg(bool sf, Reg rd, Reg rn, Reg rm) {
    word(sfb(sf) | 0x0A200000u | (rm.n() << 16) | (rn.n() << 5) | rd.n());
}
void Asm::movz(bool sf, Reg rd, uint32_t imm16, uint32_t hw) {
    word(sfb(sf) | 0x52800000u | (hw << 21) | ((imm16 & 0xffff) << 5) | rd.n());
}
void Asm::movk(bool sf, Reg rd, uint32_t imm16, uint32_t hw) {
    word(sfb(sf) | 0x72800000u | (hw << 21) | ((imm16 & 0xffff) << 5) | rd.n());
}
void Asm::movn(bool sf, Reg rd, uint32_t imm16, uint32_t hw) {
    word(sfb(sf) | 0x12800000u | (hw << 21) | ((imm16 & 0xffff) << 5) | rd.n());
}
void Asm::mov_imm(Reg rd, uint64_t v) {
    uint32_t nrs;
    if (v != 0 && encode_bitmask(v, true, &nrs) && v != ~0ull) {
        word(0xB2000000u | (nrs << 10) | (31u << 5) | rd.n());  // orr rd, xzr, #imm
        return;
    }
    int zeros = 0, ones = 0;
    for (int i = 0; i < 4; ++i) {
        const uint32_t h = uint32_t(v >> (16 * i)) & 0xffff;
        zeros += h == 0;
        ones += h == 0xffff;
    }
    if (ones > zeros) {
        bool first = true;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint32_t h = uint32_t(v >> (16 * i)) & 0xffff;
            if (h == 0xffff) continue;
            if (first) movn(true, rd, ~h & 0xffff, i);
            else movk(true, rd, h, i);
            first = false;
        }
        if (first) movn(true, rd, 0, 0);
        return;
    }
    bool first = true;
    for (uint32_t i = 0; i < 4; ++i) {
        const uint32_t h = uint32_t(v >> (16 * i)) & 0xffff;
        if (h == 0) continue;
        if (first) movz(true, rd, h, i);
        else movk(true, rd, h, i);
        first = false;
    }
    if (first) movz(true, rd, 0, 0);
}
void Asm::ubfm(bool sf, Reg rd, Reg rn, uint32_t immr, uint32_t imms) {
    word(sfb(sf) | 0x53000000u | (uint32_t(sf) << 22) | (immr << 16) | (imms << 10) | (rn.n() << 5) | rd.n());
}
void Asm::sbfm(bool sf, Reg rd, Reg rn, uint32_t immr, uint32_t imms) {
    word(sfb(sf) | 0x13000000u | (uint32_t(sf) << 22) | (immr << 16) | (imms << 10) | (rn.n() << 5) | rd.n());
}
void Asm::bfm(bool sf, Reg rd, Reg rn, uint32_t immr, uint32_t imms) {
    word(sfb(sf) | 0x33000000u | (uint32_t(sf) << 22) | (immr << 16) | (imms << 10) | (rn.n() << 5) | rd.n());
}

// ---- loads and stores ----

void Asm::ldr_u(uint32_t size, Reg rt, Reg rn, uint32_t off) {
    if (off & ((1u << size) - 1) || (off >> size) > 0xfff) std::abort();
    word(0x39400000u | (size << 30) | ((off >> size) << 10) | (rn.n() << 5) | rt.n());
}
void Asm::str_u(uint32_t size, Reg rt, Reg rn, uint32_t off) {
    if (off & ((1u << size) - 1) || (off >> size) > 0xfff) std::abort();
    word(0x39000000u | (size << 30) | ((off >> size) << 10) | (rn.n() << 5) | rt.n());
}
namespace {
uint32_t imm7(int32_t off, uint32_t scale) {
    if (off % int32_t(scale) || off / int32_t(scale) < -64 || off / int32_t(scale) > 63) std::abort();
    return uint32_t(off / int32_t(scale)) & 0x7f;
}
}  // namespace
void Asm::ldp(bool x, Reg a, Reg b, Reg rn, int32_t off) {
    word((x ? 0xA9400000u : 0x29400000u) | (imm7(off, x ? 8 : 4) << 15) | (b.n() << 10) | (rn.n() << 5) | a.n());
}
void Asm::stp(bool x, Reg a, Reg b, Reg rn, int32_t off) {
    word((x ? 0xA9000000u : 0x29000000u) | (imm7(off, x ? 8 : 4) << 15) | (b.n() << 10) | (rn.n() << 5) | a.n());
}
void Asm::stp_pre(Reg a, Reg b, Reg rn, int32_t off) {
    word(0xA9800000u | (imm7(off, 8) << 15) | (b.n() << 10) | (rn.n() << 5) | a.n());
}
void Asm::ldp_post(Reg a, Reg b, Reg rn, int32_t off) {
    word(0xA8C00000u | (imm7(off, 8) << 15) | (b.n() << 10) | (rn.n() << 5) | a.n());
}
void Asm::ldr_r(uint32_t size, Reg rt, Reg rn, Reg rm, bool scaled) {
    word(0x38606800u | (size << 30) | (rm.n() << 16) | (uint32_t(scaled) << 12) | (rn.n() << 5) | rt.n());
}
void Asm::ldrh_r(Reg rt, Reg rn, Reg rm, bool scaled) { ldr_r(1, rt, rn, rm, scaled); }
void Asm::ldr_q(VReg t, Reg rn, uint32_t off) {
    if (off & 15 || off / 16 > 0xfff) std::abort();
    word(0x3DC00000u | ((off / 16) << 10) | (rn.n() << 5) | (t.n & 31));
}
void Asm::str_q(VReg t, Reg rn, uint32_t off) {
    if (off & 15 || off / 16 > 0xfff) std::abort();
    word(0x3D800000u | ((off / 16) << 10) | (rn.n() << 5) | (t.n & 31));
}
void Asm::stp_d_pre(uint32_t a, uint32_t b, Reg rn, int32_t off) {
    word(0x6D800000u | (imm7(off, 8) << 15) | ((b & 31) << 10) | (rn.n() << 5) | (a & 31));
}
void Asm::ldp_d_post(uint32_t a, uint32_t b, Reg rn, int32_t off) {
    word(0x6CC00000u | (imm7(off, 8) << 15) | ((b & 31) << 10) | (rn.n() << 5) | (a & 31));
}

// ---- branches ----

void Asm::b(Label l) { fix(kB26, l, 0x14000000u); }
void Asm::bl(Label l) { fix(kB26, l, 0x94000000u); }
void Asm::bcond(Cond c, Label l) { fix(kB19, l, 0x54000000u | uint32_t(c)); }
void Asm::cbz(bool sf, Reg rt, Label l) { fix(kB19, l, sfb(sf) | 0x34000000u | rt.n()); }
void Asm::cbnz(bool sf, Reg rt, Label l) { fix(kB19, l, sfb(sf) | 0x35000000u | rt.n()); }
void Asm::tbz(Reg rt, uint32_t bit, Label l) {
    fix(kB14, l, ((bit >> 5) << 31) | 0x36000000u | ((bit & 31) << 19) | rt.n());
}
void Asm::tbnz(Reg rt, uint32_t bit, Label l) {
    fix(kB14, l, ((bit >> 5) << 31) | 0x37000000u | ((bit & 31) << 19) | rt.n());
}
void Asm::br(Reg rn) { word(0xD61F0000u | (rn.n() << 5)); }
void Asm::blr(Reg rn) { word(0xD63F0000u | (rn.n() << 5)); }
void Asm::ret(Reg rn) { word(0xD65F0000u | (rn.n() << 5)); }
void Asm::adr(Reg rd, Label l) { fix(kAdr, l, 0x10000000u | rd.n()); }

void Asm::mrs(Reg rt, uint32_t sr) { word(0xD5300000u | ((sr & 0x7fff) << 5) | rt.n()); }
void Asm::msr(uint32_t sr, Reg rt) { word(0xD5100000u | ((sr & 0x7fff) << 5) | rt.n()); }

// ---- layout ----

bool Asm::finish(std::vector<uint32_t>* out, std::vector<uint32_t>* relocs) {
    auto part = [](uint8_t s) { return s == kHot ? 0 : 1; };
    // a conditional branch or TBZ to the other part goes to a veneer in its
    // own part's island (one per target label and part)
    std::vector<uint32_t> island[2];       // target labels
    std::map<uint32_t, uint32_t> veneer[2];  // label -> position in the island
    std::vector<int32_t> via(fixes_.size(), -1);
    for (size_t i = 0; i < fixes_.size(); ++i) {
        const Fix& f = fixes_[i];
        const LabelPos& lp = labels_[f.label];
        if (lp.sec == kNone) return false;
        // a target at a stream's end has nothing after it in its part
        if (lp.pos == section_words(Sec(lp.sec))) return false;
        if (part(f.sec) == part(lp.sec) || f.kind == kB26) continue;
        if (f.kind == kAdr) return false;  // an address of the other part: never made
        const int p = part(f.sec);
        const auto it = veneer[p].insert({f.label, uint32_t(island[p].size())}).first;
        if (island[p].size() == it->second) island[p].push_back(f.label);
        via[i] = int32_t(it->second);
    }
    hot_part_ = uint32_t(1 + hot_.size() + island[0].size());
    veneers_ = uint32_t(island[0].size() + island[1].size());
    const uint32_t isl[2] = {uint32_t(1 + hot_.size()), uint32_t(hot_part_ + rare_.size() + cold_.size())};
    out->clear();
    out->reserve(isl[1] + island[1].size());
    out->push_back(0xD4200000u | (0xc0deu << 5));  // header: brk #0xc0de, never an entry
    out->insert(out->end(), hot_.begin(), hot_.end());
    out->insert(out->end(), island[0].size(), 0x14000000u);
    out->insert(out->end(), rare_.begin(), rare_.end());
    out->insert(out->end(), cold_.begin(), cold_.end());
    out->insert(out->end(), island[1].size(), 0x14000000u);
    relocs->clear();
    auto put = [&](FixKind kind, uint32_t at, uint32_t to, bool cross) {
        const int64_t d = int64_t(to) - int64_t(at);  // words
        uint32_t& w = (*out)[at];
        switch (kind) {
        case kB26:
            if (d < -(1 << 25) || d >= (1 << 25)) return false;
            w |= uint32_t(d) & 0x3ffffff;
            if (cross) relocs->push_back(at);
            return true;
        case kB19:
            if (d < -(1 << 18) || d >= (1 << 18)) return false;
            w |= (uint32_t(d) & 0x7ffff) << 5;
            return true;
        case kB14:
            if (d < -(1 << 13) || d >= (1 << 13)) return false;
            w |= (uint32_t(d) & 0x3fff) << 5;
            return true;
        case kAdr: {
            const int64_t bytes = d * 4;
            if (bytes < -(1 << 20) || bytes >= (1 << 20)) return false;
            w |= ((uint32_t(bytes) & 3) << 29) | (((uint32_t(bytes) >> 2) & 0x7ffff) << 5);
            return true;
        }
        }
        return false;
    };
    for (size_t i = 0; i < fixes_.size(); ++i) {
        const Fix& f = fixes_[i];
        const LabelPos& lp = labels_[f.label];
        const uint32_t at = place(Sec(f.sec), f.pos);
        const uint32_t to = via[i] >= 0 ? isl[part(f.sec)] + uint32_t(via[i]) : place(Sec(lp.sec), lp.pos);
        if (!put(FixKind(f.kind), at, to, via[i] < 0 && part(f.sec) != part(lp.sec))) return false;
    }
    for (int p = 0; p < 2; ++p)
        for (size_t k = 0; k < island[p].size(); ++k) {
            const LabelPos& lp = labels_[island[p][k]];
            if (!put(kB26, isl[p] + uint32_t(k), place(Sec(lp.sec), lp.pos), true)) return false;
        }
    std::sort(relocs->begin(), relocs->end());
    return true;
}

uint32_t Asm::offset_of(Label l) const {
    const LabelPos& lp = labels_[l.id];
    if (lp.sec == kNone) std::abort();
    return place(Sec(lp.sec), lp.pos);
}

}  // namespace van::cg
