// SPDX-License-Identifier: GPL-2.0-or-later
//
// van_codegen: the driver. Descent, the rare blocks, then one pass that
// lowers every covered word in page order into the hot or the rare stream
// (entries at block starts carry the block's charge; entries inside a block
// are stubs that charge the rest and re-establish what the code after them
// assumes), stubs for misses, exits and polls, and the unit's tables (abi.md
// §5-§13). The hot stream is the hot part, the rare stream and the stubs the
// cold part.
#include "van/codegen.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

#include "gen.h"
#include "van/engine.h"
#include "van_unit_abi.h"

namespace van::cg {

namespace {

constexpr uint8_t kPinnedMap[32] = VAN_RGN_MAP_INIT;

constexpr bool map_avoids_x18() {
    for (uint8_t h : kPinnedMap)
        if (h == 18) return false;
    return true;
}
static_assert(map_avoids_x18(), "the register map never uses host register 18");
static_assert(VAN_RGN_ABI_VERSION == VAN_UNIT_ABI_VERSION);
static_assert(VAN_RGN_MAP_PINNED == VAN_UNIT_MAP_PINNED && VAN_RGN_MAP_STATE == VAN_UNIT_MAP_STATE);
static_assert(uint32_t(Cls::kFpMem) + 1 == VAN_CODEGEN_CLASSES);

constexpr uint32_t rh(uint32_t k) { return VAN_RGN_VC_RH + 8 * k; }

}  // namespace

bool emitter_is(const FormDesc* f, EmitFn fn) { return f && f->emit == fn; }

// ---- binding data -------------------------------------------------------------

uint32_t Gen::link_index(int32_t target) {
    auto it = link_of.find(target);
    if (it != link_of.end()) return it->second;
    if (tables_fixed) std::abort();  // every link is known before code is emitted
    const uint32_t e = exit_index(target, VAN_UNIT_EXIT_BLOCK);
    links.push_back({target, e});
    link_of[target] = uint32_t(links.size() - 1);
    return uint32_t(links.size() - 1);
}

uint32_t Gen::exit_index(int32_t target, uint32_t mode) {
    auto it = exit_of.find({target, mode});
    if (it != exit_of.end()) return it->second;
    exits.push_back({target, mode});
    exit_of[{target, mode}] = uint32_t(exits.size() - 1);
    exit_stub.push_back(Label{});
    return uint32_t(exits.size() - 1);
}

uint32_t Gen::ic_index(uint32_t word) {
    if (ic_of[word] == UINT32_MAX) {
        if (tables_fixed) std::abort();
        ic_of[word] = nics++;
    }
    return ic_of[word];
}

// ---- stubs ----------------------------------------------------------------------

// Emits out of line: in the stubs, behind a branch over it when the stubs
// are the current stream (whatever precedes may fall through).
ColdScope::ColdScope(Asm& x) : a(x), s(x.section()) {
    if (s == Asm::kCold) {
        over = a.label();
        a.b(over);
    }
    a.cold();
}
ColdScope::~ColdScope() {
    if (s != Asm::kCold) a.set_section(s);
    else a.bind(over);
}

Label Gen::step(uint32_t word) {
    Label& l = step_stub[word];
    if (!l.valid()) {
        l = a.label();
        ColdScope c(a);
        a.bind(l);
        a.movz(false, kS17, word, 0);
        a.ldr_u(3, kS16, kVcpu, rh(VAN_RGN_RH_STEP));
        a.br(kS16);
    }
    return l;
}

Label Gen::poll(uint32_t word) {
    Label& l = poll_stub[word];
    if (!l.valid()) {
        l = a.label();
        ColdScope c(a);
        a.bind(l);
        a.movz(false, kS17, word, 0);
        a.ldr_u(3, kS16, kVcpu, rh(VAN_RGN_RH_POLL));
        a.br(kS16);
    }
    return l;
}

Label Gen::exit_to(int32_t target, uint32_t mode) {
    const uint32_t e = exit_index(target, mode);
    Label& l = exit_stub[e];
    if (!l.valid()) {
        l = a.label();
        ColdScope c(a);
        a.bind(l);
        a.add_any(kS17, kBinding, int64_t(exit_off(e)), kS16);
        a.ldr_u(3, kS16, kVcpu, rh(VAN_RGN_RH_EXIT));
        a.br(kS16);
    }
    return l;
}

// Poll: the pending word and the sign of the budget in one branch
// (equivalent to abi.md §13's cbnz/tbnz pair, with cbnz's range).
void Gen::emit_poll(uint32_t word) {
    const Label stub = poll(word);
    a.ldr_u(2, kS16, kVcpu, VAN_VC_PENDING);
    a.orr_reg(true, kS16, kS16, kBudget, LSR, 63);
    a.cbnz(true, kS16, stub);
}

void Gen::goto_target(int32_t target, bool poll_first, uint32_t poll_word) {
    if (poll_word == UINT32_MAX) poll_word = cur;
    if (target >= 0 && target < 4096 && in[target / 4].covered) {
        if (poll_first) emit_poll(poll_word);
        a.b(entry[target / 4]);
        return;
    }
    if (target >= 0 && target < 4096) {
        a.b(exit_to(target, VAN_UNIT_EXIT_STEP));
        return;
    }
    emit_poll(poll_word);
    const uint32_t k = link_index(target);
    a.add_any(kS17, kBinding, int64_t(link_off(k)), kS16);  // one add, two past slot 247
    a.ldp(true, kS16, kBinding, kS17, 0);
    a.br(kS16);
}

void Gen::pc_value(Reg rd, int64_t off, Reg tmp) {
    page_va(rd);
    if (off) a.add_any(rd, rd, off, tmp);
}

// ---- operands ---------------------------------------------------------------------

Reg Scratch::get() {
    if (free.empty()) {
        std::fprintf(stderr, "van_codegen: out of scratch registers\n");
        std::abort();
    }
    const Reg r = free.front();
    free.erase(free.begin());
    return r;
}

Scratch scratch_for(const Gen& g, bool mem) {
    Scratch s;
    if (!g.pinned()) {
        // T1: the pool is generator scratch
        for (uint32_t n : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u}) s.free.push_back(R(n));
        return s;
    }
    if (!mem) s.free = {kS30, kS17, kS16};
    return s;
}

Reg rd_src(Gen& g, uint32_t r, bool sp, Scratch& s) {
    if (r == 31 && !sp) return kZR;
    const uint32_t h = g.hreg(r);
    if (h != kNoReg) return R(h);
    const Reg t = s.get();
    g.a.ldr_u(3, t, kState, state_off(r));
    return t;
}

Dst rd_dst(Gen& g, uint32_t r, bool sp, Scratch& s) {
    if (r == 31 && !sp) return {};
    const uint32_t h = g.hreg(r);
    if (h != kNoReg) return {R(h), kNoReg};
    return {s.get(), r};
}

Dst rd_rw(Gen& g, uint32_t r, bool sp, Scratch& s) {
    Dst d = rd_dst(g, r, sp, s);
    if (d.store != kNoReg) g.a.ldr_u(3, d.h, kState, state_off(r));
    return d;
}

void commit(Gen& g, const Dst& d) {
    if (d.store != kNoReg) g.a.str_u(3, d.h, kState, state_off(d.store));
}

// ---- the lint ------------------------------------------------------------------------

namespace {

bool word_names_x18(uint32_t w, std::string* why) {
    const FormDesc* f = decode(w);
    if (!f) {
        if (why) *why = "does not decode";
        return true;
    }
    const int fi = kFpInfoOf(form_id(f));
    if (fi >= 0) {
        for (const FpRole& r : kFpInfo[fi].roles) {
            if (!r.width || r.kind == 1) continue;
            if (((w >> r.lsb) & 31) == 18) {
                if (why) *why = std::string(f->name) + ": general register field 18";
                return true;
            }
        }
        return false;
    }
    const bool fpldst = !std::strcmp(f->cls, "fpldst");
    for (uint16_t k = 0; k < f->nfields; ++k) {
        const FieldDesc& d = kFormFields[f->field0 + k];
        if (d.width != 5) continue;
        const char* n = d.name;
        const bool reg = !std::strcmp(n, "rd") || !std::strcmp(n, "rn") || !std::strcmp(n, "rm") ||
                         !std::strcmp(n, "ra") || !std::strcmp(n, "rt") || !std::strcmp(n, "rt2") ||
                         !std::strcmp(n, "rs");
        if (!reg) continue;
        if (fpldst && (!std::strcmp(n, "rt") || !std::strcmp(n, "rt2"))) continue;  // V registers
        if (((w >> d.lsb) & 31) == 18) {
            if (why) *why = std::string(f->name) + ": field " + n + " is 18";
            return true;
        }
    }
    return false;
}

}  // namespace

}  // namespace van::cg

// ---- public API -------------------------------------------------------------------------

using namespace van::cg;

struct van_codegen_unit {
    std::vector<uint32_t> code;     // the hot part, then the cold part
    uint32_t hot_part = 0;          // words of the hot part
    std::vector<uint32_t> relocs;   // B/BL into the other part (word indexes)
    std::vector<int32_t> entries;   // for the parts as one piece
    std::vector<int32_t> placed;    // for the last van_codegen_describe_split()
    std::vector<van_unit_link> links;
    std::vector<van_unit_exit> exits;
    std::vector<uint8_t> state;
    std::vector<uint8_t> cold;      // per guest word: in the cold part
    std::vector<uint16_t> hot;  // host instructions in its part's guest code per guest word
    uint32_t nics = 0;
    uint32_t map = 0;
    uint64_t index = 0;
    uint8_t digest[16] = {};
    van_codegen_stats st{};
};

namespace {

bool lower_all(Gen& g) {
    for (uint32_t w = 0; w < kWords; ++w) {
        g.entry[w] = g.a.label();
        g.body[w] = g.a.label();
    }
    // Links and inline caches first: their binding offsets fix the exits'.
    for (uint32_t w = 0; w < kWords; ++w) {
        const Insn& i = g.in[w];
        if (!i.covered) continue;
        const bool cross = i.target < 0 || i.target >= 4096;
        if ((i.flow == Flow::kCond || i.flow == Flow::kJump || i.flow == Flow::kCall) && cross)
            g.link_index(i.target);
        if ((i.flow == Flow::kNext || i.flow == Flow::kCond || i.flow == Flow::kCall ||
             i.flow == Flow::kCallInd || i.flow == Flow::kSvc || i.flow == Flow::kIsb) && w == kWords - 1)
            g.link_index(4096);
        if (i.cls == Cls::kInd && bits(i.w, 22, 21) != 2) g.ic_index(w);  // BR, BLR
    }
    if (g.links.size() > VAN_RGN_MAX_SLOTS || g.nics > VAN_RGN_MAX_SLOTS) return false;
    g.nlinks_fixed = uint32_t(g.links.size());
    g.nics_fixed = g.nics;
    g.tables_fixed = true;

    // A basic block is charged at its end: before its last instruction when
    // that one transfers control (its poll then sees the charge), after it
    // otherwise. An exit inside a block (a fault, a miss the fill helper
    // cannot satisfy) leaves before the block's charge, so a run entered at a
    // word that must run on gadgets reaches the exit block with its budget
    // (abi.md §13: at the latest at the next poll).
    uint32_t block_start = 0;
    for (uint32_t w = 0; w < kWords; ++w) {
        Insn& i = g.in[w];
        if (!i.covered) continue;
        g.cur = w;
        g.a.set_section(g.sec(w));
        if (i.start) {
            block_start = w;
            g.a.bind(g.entry[w]);
            g.sp_ok = false;
            g.vmask = 0;
            g.a.bind(g.body[w]);
        } else {
            g.a.bind(g.body[w]);
            // an entry inside the block: credit the words before it (the
            // block's end charges the whole block) through the unit's credit
            // routine (x16, x17 and x30 are free at an entry: a caller's
            // return address is in the ring); then re-establish the facts
            // the code after it assumes
            ColdScope cs(g.a);
            g.a.bind(g.entry[w]);
            if (!g.credit.valid()) g.credit = g.a.label();
            g.a.movz(true, kS16, w - block_start, 0);
            g.a.bl(g.credit);
            if (g.sp_ok) sp_test(g);
            v_reload(g);
            mid_entry(g, w);
            g.a.b(g.body[w]);
        }
        const uint32_t charge = g.in[block_start].charge;
        const bool last = w == block_start + charge - 1;
        if (last && i.flow != Flow::kNext) g.a.sub_imm(true, kBudget, kBudget, charge);
        switch (i.cls) {
        case Cls::kDp: lower_dp(g, i); break;
        case Cls::kAdr: lower_adr(g, i); break;
        case Cls::kBranch: lower_branch(g, i); break;
        case Cls::kInd: lower_ind(g, i); break;
        case Cls::kMem: lower_mem(g, i); break;
        case Cls::kExcl: lower_excl(g, i); break;
        case Cls::kLse: lower_lse(g, i); break;
        case Cls::kSys: lower_sys(g, i); break;
        case Cls::kFp: lower_fp(g, i); break;
        case Cls::kFpMem: lower_fpmem(g, i); break;
        case Cls::kNone: std::abort();
        }
        if (may_misalign_sp(i)) g.sp_ok = false;
        if (last && i.flow == Flow::kNext) g.a.sub_imm(true, kBudget, kBudget, charge);
        // fall through to the next word (a block start when it is in the other stream)
        if (i.flow != Flow::kJump && i.flow != Flow::kInd) {
            if (w + 1 == kWords) g.goto_target(4096, true, kWords);  // word 1023 has run: X3 at 1024
            else if (!g.in[w + 1].covered) g.a.b(g.exit_to(g.off_of(w + 1), VAN_UNIT_EXIT_STEP));
            else if (g.sec(w + 1) != g.sec(w)) g.a.b(g.body[w + 1]);
        }
    }
    if (g.credit.valid()) {
        // x26 += x16 saturating: an unlimited budget is INT64_MAX, which the
        // credit must not wrap (no flags: the credit is skipped when a
        // non-negative budget would turn negative)
        ColdScope cs(g.a);
        g.a.bind(g.credit);
        const Label kept = g.a.label();
        g.a.add_reg(true, kS16, kBudget, kS16);
        g.a.eor_reg(true, kS17, kS16, kBudget);
        g.a.bic_reg(true, kS17, kS17, kBudget);
        g.a.tbnz(kS17, 63, kept);
        g.a.mov(kBudget, kS16);
        g.a.bind(kept);
        g.a.ret(kS30);
    }
    return true;
}

}  // namespace

extern "C" {

uint32_t van_codegen_abi_version(void) { return VAN_UNIT_ABI_VERSION; }

uint32_t van_codegen_version(void) { return VAN_CODEGEN_VERSION; }

int van_codegen_host_reg(uint32_t map, uint32_t guest) {
    if (map != VAN_UNIT_MAP_PINNED || guest > 31) return -1;
    const uint8_t h = kPinnedMap[guest];
    return h == 0xff ? -1 : int(h);
}

van_codegen_unit* van_codegen_generate(const void* page, const uint16_t* hints, size_t nhints,
                                       uint32_t map, uint32_t flags, int* err) {
    int dummy;
    if (!err) err = &dummy;
    *err = 0;
    if (map > VAN_UNIT_MAP_STATE || (flags & ~2047u)) {
        *err = VAN_CODEGEN_E_ARG;
        return nullptr;
    }
    uint32_t words[kWords];
    std::memcpy(words, page, sizeof words);
    std::vector<uint32_t> code, relocs;
    std::unique_ptr<Gen> gp;
    for (int attempt = 0; attempt < 2; ++attempt) {
        gp = std::make_unique<Gen>();
        Gen& g = *gp;
        g.words = words;
        g.map = map;
        g.flags = flags | (attempt ? Gen::kLongTb : 0);
        for (uint32_t r = 0; r < 32; ++r) g.host[r] = map == VAN_UNIT_MAP_PINNED ? kPinnedMap[r] : uint8_t(kNoReg);
        g.step_stub.assign(kWords + 1, Label{});
        g.poll_stub.assign(kWords + 1, Label{});
        descend(g, hints, nhints);
        plan_rare(g);
        plan_merges(g);
        plan_memo(g);
        if (!g.st.covered) {
            *err = VAN_CODEGEN_E_EMPTY;
            return nullptr;
        }
        if (!lower_all(g)) {
            *err = VAN_CODEGEN_E_SIZE;
            return nullptr;
        }
        if (g.a.finish(&code, &relocs)) break;
        if (attempt == 1) {
            *err = VAN_CODEGEN_E_SIZE;
            return nullptr;
        }
    }
    Gen& g = *gp;
    const uint32_t hot_part = g.a.hot_part();
    if (hot_part * 4ull > VAN_RGN_MAX_CODE || (code.size() - hot_part) * 4 > VAN_RGN_MAX_CODE ||
        g.exits.size() > VAN_RGN_MAX_SLOTS) {
        *err = VAN_CODEGEN_E_SIZE;
        return nullptr;
    }
    if (flags & VAN_CODEGEN_F_LINT) {
        for (size_t k = 0; k < code.size(); ++k) {
            std::string why;
            if (word_names_x18(code[k], &why)) {
                std::fprintf(stderr, "van_codegen: lint: word %zu (%08x): %s\n", k, code[k], why.c_str());
                *err = VAN_CODEGEN_E_LINT;
                return nullptr;
            }
        }
    }
    auto u = new van_codegen_unit;
    u->code = std::move(code);
    u->hot_part = hot_part;
    u->relocs = std::move(relocs);
    u->entries.assign(kWords, 0);
    u->state.assign(kWords, 0);
    u->cold.assign(kWords, 0);
    u->hot.assign(kWords, 0);
    // a word's code runs from its block's charge (block start) or its body to
    // the next covered word's of its stream
    uint32_t prev[2] = {kWords, kWords}, prev_at[2] = {0, 0};
    for (uint32_t w = 0; w < kWords; ++w) {
        u->state[w] = g.in[w].covered ? 2 : g.in[w].reached ? 1 : 0;
        if (!g.in[w].covered) continue;
        u->entries[w] = int32_t(g.a.offset_of(g.entry[w]));
        const int k = g.in[w].rare ? 1 : 0;
        u->cold[w] = uint8_t(k);
        const uint32_t at = g.a.offset_of(g.in[w].start ? g.entry[w] : g.body[w]);
        if (prev[k] < kWords) u->hot[prev[k]] = uint16_t(at - prev_at[k]);
        prev[k] = w;
        prev_at[k] = at;
    }
    const uint32_t ends[2] = {g.a.place(Asm::kHot, g.a.section_words(Asm::kHot)),
                              g.a.place(Asm::kRare, g.a.section_words(Asm::kRare))};
    for (int k = 0; k < 2; ++k)
        if (prev[k] < kWords) u->hot[prev[k]] = uint16_t(ends[k] - prev_at[k]);
    u->links = g.links;
    u->exits = g.exits;
    u->nics = g.nics;
    u->map = map;
    u->index = van_code_hash(words, kWords);
    van_unit_digest(page, u->digest);
    u->st = g.st;
    u->st.links = uint32_t(g.links.size());
    u->st.ics = g.nics;
    u->st.exits = uint32_t(g.exits.size());
    u->st.hot_words = g.a.section_words(Asm::kHot);
    u->st.cold_words = uint32_t(u->code.size()) - hot_part;
    u->st.veneers = g.a.veneers();
    return u;
}

void van_codegen_free(van_codegen_unit* u) { delete u; }
size_t van_codegen_code_size(const van_codegen_unit* u) { return u->code.size() * 4; }
size_t van_codegen_hot_size(const van_codegen_unit* u) { return size_t(u->hot_part) * 4; }
const uint32_t* van_codegen_code(const van_codegen_unit* u) { return u->code.data(); }
const uint32_t* van_codegen_relocs(const van_codegen_unit* u, size_t* n) {
    *n = u->relocs.size();
    return u->relocs.data();
}

int van_codegen_place(const van_codegen_unit* u, const void* hot, const void* cold, uint32_t* hot_out,
                      uint32_t* cold_out) {
    const int64_t h = int64_t(reinterpret_cast<uintptr_t>(hot)), c = int64_t(reinterpret_cast<uintptr_t>(cold));
    if ((h | c) & 3) return -1;
    const uint32_t nh = u->hot_part, nc = uint32_t(u->code.size()) - nh;
    std::memcpy(hot_out, u->code.data(), size_t(nh) * 4);
    if (nc) std::memcpy(cold_out, u->code.data() + nh, size_t(nc) * 4);
    // each relocation is a B or BL whose displacement, as made, is for the
    // parts as one piece (the cold part at hot + 4 * nh)
    const int64_t shift = (c - h) / 4 - int64_t(nh);  // how far the cold part moved, in words
    for (uint32_t k : u->relocs) {
        const uint32_t w = u->code[k];
        const int64_t d = sext(w & 0x3ffffff, 26) + (k < nh ? shift : -shift);
        if (d < -(1 << 25) || d >= (1 << 25)) return -1;
        (k < nh ? hot_out[k] : cold_out[k - nh]) = (w & 0xfc000000u) | (uint32_t(d) & 0x3ffffff);
    }
    return 0;
}

void van_codegen_describe_split(van_codegen_unit* u, const void* hot, const void* cold, van_unit* out) {
    van_codegen_describe(u, hot, out);
    const int64_t shift =
        (int64_t(reinterpret_cast<uintptr_t>(cold)) - int64_t(reinterpret_cast<uintptr_t>(hot))) / 4 -
        int64_t(u->hot_part);
    u->placed.assign(kWords, 0);
    for (uint32_t w = 0; w < kWords; ++w) {
        const int32_t e = u->entries[w];
        u->placed[w] = e && uint32_t(e) >= u->hot_part ? int32_t(e + shift) : e;
    }
    out->cold = u->code.size() > u->hot_part ? cold : nullptr;
    out->entries = u->placed.data();
}

void van_codegen_describe(const van_codegen_unit* u, const void* code, van_unit* out) {
    std::memset(out, 0, sizeof *out);
    out->abi = VAN_UNIT_ABI_VERSION;
    out->map = u->map;
    out->map_hash = van_unit_map_hash(u->map);
    out->profile_hash = van_unit_profile_hash();
    out->index = u->index;
    std::memcpy(out->digest, u->digest, 16);
    // the parts as one piece: the cold part right after the hot part
    out->code = code;
    out->code_size = size_t(u->hot_part) * 4;
    out->cold = u->code.size() > u->hot_part ? static_cast<const uint8_t*>(code) + out->code_size : nullptr;
    out->cold_size = (u->code.size() - u->hot_part) * 4;
    out->entries = u->entries.data();
    out->links = u->links.data();
    out->exits = u->exits.data();
    out->nlinks = uint32_t(u->links.size());
    out->nics = u->nics;
    out->nexits = uint32_t(u->exits.size());
    out->flags = 0;
}

const van_codegen_stats* van_codegen_unit_stats(const van_codegen_unit* u) { return &u->st; }
int van_codegen_word_state(const van_codegen_unit* u, uint32_t i) { return i < kWords ? u->state[i] : 0; }
uint32_t van_codegen_entry(const van_codegen_unit* u, uint32_t i) { return i < kWords ? u->entries[i] : 0; }
uint32_t van_codegen_word_size(const van_codegen_unit* u, uint32_t i) { return i < kWords ? u->hot[i] : 0; }
int van_codegen_word_cold(const van_codegen_unit* u, uint32_t i) { return i < kWords ? u->cold[i] : 0; }

}  // extern "C"
