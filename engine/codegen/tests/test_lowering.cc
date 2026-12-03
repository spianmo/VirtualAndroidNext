// SPDX-License-Identifier: GPL-2.0-or-later
//
// Descent and lowering against expected instruction lists (abi.md §19), the
// unit tables (entries, links, exits) against van_unit_abi.h, and the lint
// over units generated from pages of random words with every word a hint.
#include <cstring>
#include <sstream>
#include <string>
#include <vector>

#include "check_util.h"
#include "gen.h"
#include "van/codegen.h"

namespace {

using namespace van::cg;

// Checks code[at...] against lines "FORM field=value ..." (fields by the
// decode table's names; branch offsets are not compared).
bool expect_list(const uint32_t* code, size_t n, size_t at, const std::vector<std::string>& want) {
    bool ok = true;
    for (size_t k = 0; k < want.size(); ++k) {
        if (at + k >= n) {
            std::fprintf(stderr, "  expected %s past the end\n", want[k].c_str());
            return false;
        }
        const uint32_t w = code[at + k];
        const van::FormDesc* f = van::decode(w);
        std::istringstream is(want[k]);
        std::string name;
        is >> name;
        bool line_ok = f && name == f->name;
        std::string kv;
        while (line_ok && is >> kv) {
            const size_t eq = kv.find('=');
            const std::string fn = kv.substr(0, eq);
            const uint32_t v = uint32_t(std::stoul(kv.substr(eq + 1), nullptr, 0));
            bool found = false;
            const uint32_t got = van::form_field(f, w, fn.c_str(), &found);
            line_ok = found && got == v;
        }
        if (!line_ok) {
            std::fprintf(stderr, "  word %zu: %08x (%s), expected %s\n", at + k, w, f ? f->name : "?", want[k].c_str());
            ok = false;
        }
    }
    return ok;
}

struct Page {
    uint32_t w[1024];
    Page() {
        for (uint32_t& x : w) x = 0;  // UDF #0
    }
};

// The target of the branch at code[at] (B, B.cond, CBZ/CBNZ, TBZ/TBNZ), in words.
size_t branch_to(const uint32_t* code, size_t at) {
    const uint32_t w = code[at];
    int64_t off = 0;
    if ((w & 0x7C000000u) == 0x14000000u) off = sext(w & 0x3ffffff, 26);
    else if ((w & 0x7E000000u) == 0x34000000u || (w & 0xFF000010u) == 0x54000000u) off = sext((w >> 5) & 0x7ffff, 19);
    else if ((w & 0x7E000000u) == 0x36000000u) off = sext((w >> 5) & 0x3fff, 14);
    else std::abort();
    return size_t(int64_t(at) + off);
}

// The same, through a veneer of either part's island (a64enc.h): where the
// code continues.
size_t branch_target(const van_codegen_unit* u, const uint32_t* code, size_t at) {
    const size_t t = branch_to(code, at);
    const van_codegen_stats* s = van_codegen_unit_stats(u);
    const size_t hot_end = van_codegen_hot_size(u) / 4, hot_island = hot_end - 1 - s->hot_words;
    const size_t n = van_codegen_code_size(u) / 4, cold_island = s->veneers - hot_island;
    const bool island = (t >= 1 + s->hot_words && t < hot_end) || t >= n - cold_island;
    return island ? branch_to(code, t) : t;
}

}  // namespace

void run_lowering_tests() {
    // ---- the page memo (abi.md §20, v2): ldr w0, [x2, #12] and ldr x8, [sp, #16], every slot checked ----
    {
        Page p;
        p.w[0] = 0xB9400C40u;  // ldr w0, [x2, #12]
        p.w[1] = 0xF9400BE8u;  // ldr x8, [sp, #16]
        p.w[2] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u =
            van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_MEMO_ALL, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            CHECK(VAN_RGN_TLB_MEMO(2) == -48 && VAN_RGN_TLB_MEMO(VAN_RGN_TLB_MEMO_SP) == -512);
            // slot 2 at -48 from the read TLB (imm7 -6), SP's slot 31 at -512 (imm7 -64)
            CHECK(expect_list(c, n, 1, {
                "ADD_imm rd=16 rn=2 imm12=12", "AND_imm rd=16 rn=16 N=1 imms=55",
                "LDP_x_off rt=30 rt2=17 rn=23 imm7=122", "EOR_reg rd=30 rn=16 rm=30", "ADD_imm rd=30 rn=30 imm12=3",
                "UBFM rd=30 rn=30 immr=12 imms=63", "CBNZ rt=30", "LDR_w_reg rt=0 rn=16 rm=17",
                "AND_imm rd=16 rn=28", "CBNZ rt=16",
                "ADD_imm rd=16 rn=28 imm12=16", "AND_imm rd=16 rn=16", "LDP_x_off rt=30 rt2=17 rn=23 imm7=64",
                "EOR_reg rd=30 rn=16 rm=30", "ADD_imm rd=30 rn=30 imm12=7", "UBFM rd=30 rn=30 immr=12",
                "CBNZ rt=30", "LDR_x_reg rt=8 rn=16 rm=17"}));
            // a memo miss probes the TLB out of line and copies the entry it read to the slot
            const size_t miss = branch_target(u, c, 7);
            CHECK(expect_list(c, n, miss, {
                "UBFM rd=17 rn=16 immr=12 imms=24", "ADD_reg rd=17 rn=23 rm=17 imm6=4", "LDP_x_off rt=30 rt2=17 rn=17",
                "STP_x_off rt=30 rt2=17 rn=23 imm7=122", "SUB_reg rd=30 rn=16 rm=30", "ADD_imm rd=30 rn=30 imm12=3",
                "UBFM rd=30 rn=30 immr=12 imms=63", "CBNZ rt=30", "B"}));
            if (miss + 8 < n) CHECK(branch_target(u, c, miss + 8) == 8);  // back to the access
            // the fill helper's call when the TLB misses too
            if (miss + 7 < n) {
                const size_t fill = branch_target(u, c, miss + 7);
                CHECK(expect_list(c, n, fill, {"MOVZ rd=17 imm16=3", "LDR_x_uimm rt=30 rn=25 imm12=100", "BLR rn=30",
                                               "CBZ rt=16"}));
                if (fill + 3 < n) CHECK(branch_target(u, c, fill + 3) == 1);  // the probe again
            }
            van_codegen_free(u);
        }
        // a store uses the write memo
        p.w[0] = 0xB9000C40u;  // str w0, [x2, #12]
        u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_MEMO_ALL, &err);
        CHECK(u);
        if (u) {
            CHECK(expect_list(van_codegen_code(u), van_codegen_code_size(u) / 4, 3,
                              {"LDP_x_off rt=30 rt2=17 rn=24 imm7=122"}));
            van_codegen_free(u);
        }
        // without VAN_CODEGEN_F_MEMO_ALL a slot the run has not written is cold: the TLB probe
        // inline (here the write TLB), no copy to a slot no access checks warm
        u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u);
        if (u) {
            CHECK(expect_list(van_codegen_code(u), van_codegen_code_size(u) / 4, 1, {
                "ADD_imm rd=16 rn=2 imm12=12", "AND_imm rd=16 rn=16 N=1 imms=55", "UBFM rd=17 rn=16 immr=12 imms=24",
                "ADD_reg rd=17 rn=24 rm=17 imm6=4", "LDP_x_off rt=30 rt2=17 rn=17", "SUB_reg rd=30 rn=16 rm=30",
                "ADD_imm rd=30 rn=30 imm12=3", "UBFM rd=30 rn=30 immr=12 imms=63", "CBNZ rt=30",
                "STR_w_reg rt=0 rn=16 rm=17"}));
            van_codegen_free(u);
        }
    }
    // ---- warm slots: written by this run on every path (plan_memo) ----
    {
        Page p;
        p.w[0] = 0xB9400C40u;  // ldr w0, [x2, #12]    cold: TLB, the entry copied to slot 2
        p.w[1] = 0x34000060u;  // cbz w0, 1f
        p.w[2] = 0xB9404041u;  // ldr w1, [x2, #64]    warm: slot 2 first
        p.w[3] = 0xB9000041u;  // str w1, [x2]         the write memo: cold, no copy (no warm user)
        p.w[4] = 0x91010042u;  // 1: add x2, x2, #64
        p.w[5] = 0xF9400043u;  //    ldr x3, [x2]      x2 kept its slot, cold: the back edge loaded x2
        p.w[6] = 0xF9400062u;  //    ldr x2, [x3]      x2 loaded: its slot is cold after it
        p.w[7] = 0xB5FFFFA2u;  //    cbnz x2, 1b       the loop's head: slot 2 cold on the back edge
        p.w[8] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            auto first_after = [&](size_t at, uint32_t word, uint32_t mask) {
                while (at < n && (c[at] & mask) != word) ++at;
                return at;
            };
            // word 0: the TLB, the entry copied to read slot 2 (word 2 checks it warm)
            size_t at = first_after(1, 0x92400000u, 0xFFC00000u);
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=16 N=1 imms=55", "UBFM rd=17 rn=16 immr=12 imms=24",
                                         "ADD_reg rd=17 rn=23 rm=17 imm6=4", "LDP_x_off rt=30 rt2=17 rn=17",
                                         "STP_x_off rt=30 rt2=17 rn=23 imm7=122", "SUB_reg rd=30 rn=16 rm=30"}));
            // word 2: the memo first (slot 2 of the read memo)
            at = van_codegen_entry(u, 2);
            at = first_after(at, 0x92400000u, 0xFFC00000u);  // and x16, ..., #untag
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=16 N=1 imms=55", "LDP_x_off rt=30 rt2=17 rn=23 imm7=122",
                                         "EOR_reg rd=30 rn=16 rm=30", "ADD_imm rd=30 rn=30 imm12=3",
                                         "UBFM rd=30 rn=30 immr=12 imms=63", "CBNZ rt=30",
                                         "LDR_w_reg rt=1 rn=16 rm=17"}));
            // word 3: the write TLB
            at = first_after(at + 7, 0x92400000u, 0xFFC00000u);
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=2 N=1 imms=55", "UBFM rd=17 rn=16 immr=12 imms=24",
                                         "ADD_reg rd=17 rn=24 rm=17 imm6=4", "LDP_x_off rt=30 rt2=17 rn=17",
                                         "SUB_reg rd=30 rn=16 rm=30"}));
            // the loop's head (word 4) is reached with slot 2 written (word 0) and from the back
            // edge with x2 loaded: cold, the TLB
            at = van_codegen_entry(u, 4);
            at = first_after(at, 0x92400000u, 0xFFC00000u);
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=2 N=1 imms=55", "UBFM rd=17 rn=16 immr=12 imms=24"}));
            van_codegen_free(u);
        }
        // a loop's head takes its back edge's slots: the post-indexed base is checked warm in
        // every iteration (only the first may miss)
        Page q;
        q.w[0] = 0xF8408443u;  // 1: ldr x3, [x2], #8
        q.w[1] = 0xF1000484u;  //    subs x4, x4, #1
        q.w[2] = 0x54FFFFC1u;  //    b.ne 1b
        q.w[3] = 0xD65F03C0u;  // ret
        u = van_codegen_generate(q.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            size_t at = 0;
            while (at < n && (c[at] & 0xFFC00000u) != 0x92400000u) ++at;
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=2 N=1 imms=55", "LDP_x_off rt=30 rt2=17 rn=23 imm7=122",
                                         "EOR_reg rd=30 rn=16 rm=30", "ADD_imm rd=30 rn=30 imm12=7"}));
            van_codegen_free(u);
        }
        // a loop entered from a block before it (memset's shape): the head's slots come from its
        // backward edge, not from what is warm on entry (nothing): the stored-through base (x3
        // from x0: slot 0) is warm, a base the loop reloads (x8) is cold
        Page r;
        r.w[0] = 0x927CEC03u;  // and x3, x0, #~15
        r.w[1] = 0xAD010060u;  // 1: stp q0, q0, [x3, #32]
        r.w[2] = 0xF9400108u;  //    ldr x8, [x8]
        r.w[3] = 0x91010063u;  //    add x3, x3, #64
        r.w[4] = 0xF1010042u;  //    subs x2, x2, #64
        r.w[5] = 0x54FFFF88u;  //    b.hi 1b
        r.w[6] = 0xD65F03C0u;  // ret
        u = van_codegen_generate(r.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            size_t at = van_codegen_entry(u, 1);
            while (at < n && (c[at] & 0xFFC00000u) != 0x92400000u) ++at;  // and x16, ..., #untag
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=16 N=1 imms=55", "LDP_x_off rt=30 rt2=17 rn=24 imm7=126"}));
            ++at;  // the next access in the body: ldr x8, [x8]
            while (at < n && (c[at] & 0xFFC00000u) != 0x92400000u) ++at;
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=8 N=1 imms=55", "UBFM rd=17 rn=16 immr=12 imms=24"}));
            van_codegen_free(u);
        }
    }
    // ---- the page's landing pads are entries (function starts a profile has not seen) ----
    {
        Page p;
        p.w[0] = 0xD65F03C0u;  // ret                 (the hint)
        p.w[4] = 0xD503245Fu;  // bti c
        p.w[5] = 0x91000400u;  // add x0, x0, #1
        p.w[6] = 0xD65F03C0u;  // ret
        p.w[8] = 0xD503233Fu;  // paciasp
        p.w[9] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u && err == 0);
        if (u) {
            for (uint32_t w : {4u, 5u, 6u, 8u, 9u}) CHECK(van_codegen_word_state(u, w) == 2);
            CHECK(van_codegen_entry(u, 4) != 0 && van_codegen_entry(u, 8) != 0);
            van_codegen_free(u);
        }
        u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_NO_PADS, &err);
        CHECK(u);
        if (u) {
            for (uint32_t w : {4u, 5u, 6u, 8u, 9u}) CHECK(van_codegen_word_state(u, w) == 0);
            van_codegen_free(u);
        }
    }
    // ---- a guest call: the callee writes the state, so held V registers are loaded again after it ----
    {
        Page p;
        p.w[0] = 0x1E222820u;  // fadd s0, s1, s2   (v0 held)
        p.w[1] = 0x94000002u;  // bl 0xc            (the callee at word 3; returns to word 2)
        p.w[2] = 0x1E202801u;  // fadd s1, s0, s0   (v0 from the state after the call)
        p.w[3] = 0x1E242860u;  // fadd s0, s3, s4   (the callee writes v0 through)
        p.w[4] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            size_t at = 0;
            while (at < n && (c[at] & 0xFC000000u) != 0x94000000u) ++at;  // the unit's one bl
            CHECK(at + 1 < n);
            // the block after the call loads v0 from the state before its fadd (the callee wrote it there)
            size_t fa = at + 1;
            while (fa < n && (c[fa] & 0xFF20FC00u) != 0x1E202800u) ++fa;  // FADD (scalar)
            bool fresh = false;
            for (size_t k = at + 1; k < fa; ++k) fresh = fresh || c[k] == 0x3DC08280u;  // ldr q0, [x20, #0x200]
            CHECK(fa < n && fresh);
            van_codegen_free(u);
        }
    }
    // ---- ART's stack overflow probe leaves SP's page: x16 takes its own slot, SP keeps slot 31 ----
    {
        Page p;
        p.w[0] = 0xD1400BF0u;  // sub x16, sp, #2, lsl #12
        p.w[1] = 0xB940021Fu;  // ldr wzr, [x16]
        p.w[2] = 0xA9BF7BFDu;  // stp x29, x30, [sp, #-16]!
        p.w[3] = 0x910003FDu;  // mov x29, sp
        p.w[4] = 0xF94007A0u;  // ldr x0, [x29, #8]     x29 from SP: slot 31
        p.w[5] = 0xA8C17BFDu;  // ldp x29, x30, [sp], #16
        p.w[6] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            // the untagged addresses of words 1 (ldr wzr), 2 (stp, SP) and 4 (ldr x0, [x29]) in order
            std::vector<size_t> ats;
            for (size_t at = van_codegen_entry(u, 0); at < n && ats.size() < 3; ++at)
                if ((c[at] & 0xFFFFFC1Fu) == 0x9240DC10u) ats.push_back(at);  // and x16, xN, #untag
            CHECK(ats.size() == 3);
            if (ats.size() == 3) {
                // ldr wzr, [x16]: the TLB inline (x16's own slot is cold), not SP's slot
                CHECK(expect_list(c, n, ats[0] + 1, {"UBFM rd=17 rn=16 immr=12 imms=24"}));
                // ldr x0, [x29, #8]: SP's slot (-512 from the read TLB: imm7 -64), checked first
                CHECK(expect_list(c, n, ats[2] + 1, {"LDP_x_off rt=30 rt2=17 rn=23 imm7=64"}));
            }
            van_codegen_free(u);
        }
    }
    // ---- a register offset uses its index's slot (strcmp: x10 = x1 - x0 keeps x1's slot) ----
    {
        Page p;
        p.w[0] = 0xCB00002Au;  // sub x10, x1, x0
        p.w[1] = 0xF86A6803u;  // 1: ldr x3, [x0, x10]   x1's slot (1)
        p.w[2] = 0xF8408402u;  //    ldr x2, [x0], #8    x0's slot (0)
        p.w[3] = 0xEB03005Fu;  //    cmp x2, x3
        p.w[4] = 0x54FFFFA0u;  //    b.eq 1b
        p.w[5] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            size_t at = van_codegen_entry(u, 1);
            while (at < n && (c[at] & 0xFFC00000u) != 0x92400000u) ++at;  // and x16, x16, #untag
            // slot 1 at -32 (imm7 -4), checked first in the loop
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=16 N=1 imms=55", "LDP_x_off rt=30 rt2=17 rn=23 imm7=124"}));
            ++at;
            while (at < n && (c[at] & 0xFFC00000u) != 0x92400000u) ++at;
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=0 N=1 imms=55", "LDP_x_off rt=30 rt2=17 rn=23 imm7=126"}));
            van_codegen_free(u);
        }
    }
    // ---- the memo slot from where the base points (plan_memo) and runs across data processing ----
    {
        Page p;
        p.w[0] = 0x91004268u;  // add x8, x19, #16: x8 keeps x19's slot
        p.w[1] = 0xF9400109u;  // ldr x9, [x8]
        p.w[2] = 0xF9400401u;  // 1: ldr x1, [x0, #8]
        p.w[3] = 0x8B010042u;  //    add x2, x2, x1 (between members of one run)
        p.w[4] = 0xF9400000u;  //    ldr x0, [x0]   (the run's last member writes the base)
        p.w[5] = 0xB5FFFFA0u;  //    cbnz x0, 1b
        p.w[6] = 0xD65F03C0u;  // ret
        const uint16_t hints[] = {0, 2};
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, hints, 2, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            CHECK(van_codegen_unit_stats(u)->merged_accesses == 1);
            // x19's slot, cold at the unit's entry: the TLB (no copy: no access checks it warm)
            CHECK(expect_list(c, n, 1, {"ADD_imm rd=8 rn=19 imm12=16", "AND_imm rd=16 rn=8 N=1 imms=55",
                                        "UBFM rd=17 rn=16 immr=12 imms=24", "ADD_reg rd=17 rn=23 rm=17 imm6=4",
                                        "LDP_x_off rt=30 rt2=17 rn=17", "SUB_reg rd=30 rn=16 rm=30"}));
            // the loop's base was loaded on the back edge: cold, the TLB, one probe of the window
            // [x0, +16) for both
            size_t at = van_codegen_entry(u, 2);
            while (at < n && c[at] != 0x9240DC10u) ++at;  // the run's probe: and x16, x0, #untag
            CHECK(expect_list(c, n, at, {"AND_imm rd=16 rn=0 N=1 imms=55", "UBFM rd=17 rn=16 immr=12 imms=24",
                                         "ADD_reg rd=17 rn=23 rm=17 imm6=4", "LDP_x_off rt=30 rt2=17 rn=17",
                                         "SUB_reg rd=30 rn=16 rm=30", "ADD_imm rd=30 rn=30 imm12=15",
                                         "UBFM rd=30 rn=30 immr=12 imms=63", "CBNZ rt=30",
                                         "ADD_reg rd=16 rn=16 rm=17", "LDUR_x rt=1 rn=16 imm9=8",
                                         "ADD_reg rd=2 rn=2 rm=1", "LDUR_x rt=0 rn=16 imm9=0"}));
            van_codegen_free(u);
        }
        // VAN_CODEGEN_F_NARROW_MERGE: the add ends the run; VAN_CODEGEN_F_NO_PROV: x8 uses its own slot
        u = van_codegen_generate(p.w, hints, 2, VAN_UNIT_MAP_PINNED,
                                 VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_NARROW_MERGE | VAN_CODEGEN_F_NO_PROV, &err);
        CHECK(u);
        if (u) {
            CHECK(van_codegen_unit_stats(u)->merged_accesses == 0);
            CHECK(expect_list(van_codegen_code(u), van_codegen_code_size(u) / 4, 1,
                              {"ADD_imm rd=8 rn=19 imm12=16", "AND_imm rd=16 rn=8 N=1 imms=55",
                               "LDP_x_off rt=30 rt2=17 rn=23 imm7=110"}));
            van_codegen_free(u);
        }
    }
    // ---- V registers held in host registers within a block, written through ----
    {
        Page p;
        p.w[0] = 0x1E222820u;  // fadd s0, s1, s2
        p.w[1] = 0x1E210803u;  // fmul s3, s0, s1   (s0, s1 held)
        p.w[2] = 0x3DC00044u;  // ldr q4, [x2]
        p.w[3] = 0x4E23D485u;  // fadd v5.4s, v4.4s, v3.4s
        p.w[4] = 0x3D800445u;  // str q5, [x2, #16] (q5 held)
        p.w[5] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u =
            van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_MEMO_ALL, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            CHECK(VAN_ST_V == 0x200);  // v0 at imm12 32 (scaled by 16)
            CHECK(expect_list(c, n, 1, {
                "LDR_v_uimm rt=2 rn=20 imm12=34", "LDR_v_uimm rt=1 rn=20 imm12=33", "LDR_v_uimm rt=0 rn=20 imm12=32",
                "FADD_f rd=0 rn=1 rm=2", "STR_v_uimm rt=0 rn=20 imm12=32",
                "LDR_v_uimm rt=3 rn=20 imm12=35", "FMUL_f rd=3 rn=0 rm=1", "STR_v_uimm rt=3 rn=20 imm12=35",
                "AND_imm rd=16 rn=2 N=1 imms=55", "LDP_x_off rt=30 rt2=17 rn=23 imm7=122", "EOR_reg rd=30 rn=16 rm=30",
                "ADD_imm rd=30 rn=30 imm12=15", "UBFM rd=30 rn=30 immr=12 imms=63", "CBNZ rt=30",
                "LDR_v_reg rt=4 rn=16 rm=17", "STR_v_uimm rt=4 rn=20 imm12=36",
                "LDR_v_uimm rt=5 rn=20 imm12=37", "FADD_v rd=5 rn=4 rm=3", "STR_v_uimm rt=5 rn=20 imm12=37"}));
            // the store of q5 uses the held register
            CHECK(expect_list(c, n, 20, {"ADD_imm rd=16 rn=2 imm12=16", "AND_imm rd=16 rn=16 N=1 imms=55",
                                         "LDP_x_off rt=30 rt2=17 rn=24 imm7=122", "EOR_reg rd=30 rn=16 rm=30",
                                         "ADD_imm rd=30 rn=30 imm12=15", "UBFM rd=30 rn=30 immr=12 imms=63",
                                         "CBNZ rt=30", "STR_v_reg rt=5 rn=16 rm=17"}));
            // the fill helper's return loads the held registers again before the probe runs again
            const size_t miss = branch_target(u, c, 14);
            const size_t fill = branch_target(u, c, miss + 7);
            CHECK(expect_list(c, n, fill, {"MOVZ rd=17 imm16=15", "LDR_x_uimm rt=30 rn=25 imm12=100", "BLR rn=30",
                                           "LDR_v_uimm rt=0 rn=20 imm12=32", "LDR_v_uimm rt=1 rn=20 imm12=33",
                                           "LDR_v_uimm rt=2 rn=20 imm12=34", "LDR_v_uimm rt=3 rn=20 imm12=35",
                                           "CBZ rt=16"}));
            // an entry in the middle of the block loads them too (after its credit: movz, bl)
            const uint32_t e1 = van_codegen_entry(u, 2);
            CHECK(expect_list(c, n, e1 + 2, {"LDR_v_uimm rt=0 rn=20 imm12=32", "LDR_v_uimm rt=1 rn=20 imm12=33",
                                             "LDR_v_uimm rt=2 rn=20 imm12=34", "LDR_v_uimm rt=3 rn=20 imm12=35", "B"}));
            van_codegen_free(u);
        }
        u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_NO_VCACHE, &err);
        CHECK(u);
        if (u) {
            CHECK(expect_list(van_codegen_code(u), van_codegen_code_size(u) / 4, 6, {
                "LDR_v_uimm rt=1 rn=20 imm12=33", "LDR_v_uimm rt=0 rn=20 imm12=32", "LDR_v_uimm rt=3 rn=20 imm12=35",
                "FMUL_f rd=3 rn=0 rm=1"}));
            van_codegen_free(u);
        }
    }
    // ---- every LSE form is covered (LD<op>, ST<op>, SWP, CAS; all sizes and orderings); CASP is not ----
    {
        Page p;
        uint32_t k = 0;
        for (uint32_t size = 0; size < 4; ++size)
            for (uint32_t ar = 0; ar < 4; ++ar) {
                for (uint32_t op = 0; op < 9; ++op) {  // LDADD .. LDUMIN, SWP
                    const uint32_t o3 = op == 8, opc = op == 8 ? 0 : op;
                    const uint32_t rt = (k % 3) == 2 ? 31 : 2;  // ST<op> aliases among them
                    p.w[k++] = 0x38200000u | (size << 30) | (ar << 22) | (1u << 16) | (o3 << 15) | (opc << 12) |
                               (3u << 5) | rt;
                }
                p.w[k++] = 0x08A07C00u | (size << 30) | ((ar & 1) << 22) | (1u << 16) | ((ar >> 1) << 15) |
                           (3u << 5) | 2;  // CAS, CASA, CASL, CASAL
            }
        const uint32_t ncov = k;
        p.w[k++] = 0x48207C82u;  // casp x0, x1, x2, x3, [x4]
        p.w[k++] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        for (uint32_t map = 0; map < 2; ++map) {
            int err = 0;
            van_codegen_unit* u = van_codegen_generate(p.w, &hint, 1, map, VAN_CODEGEN_F_LINT, &err);
            CHECK(u && err == 0);
            if (!u) continue;
            uint32_t covered = 0;
            for (uint32_t w = 0; w < ncov; ++w) covered += van_codegen_word_state(u, w) == 2;
            CHECK(covered == ncov);
            CHECK(van_codegen_word_state(u, ncov) == 1);  // CASP: reached, on gadgets
            van_codegen_free(u);
        }
    }
    // ---- the hot sequences of abi.md §19 with the pinned map (v1 probes: no memo) ----
    {
        Page p;
        p.w[0] = 0x8B020020u;  // add x0, x1, x2
        p.w[1] = 0xB9400C40u;  // ldr w0, [x2, #12]
        p.w[2] = 0x8B0700C5u;  // add x5, x6, x7
        p.w[3] = 0xF9400BE8u;  // ldr x8, [sp, #16]
        p.w[4] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_PINNED,
                                                   VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_NO_MEMO, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4;
            for (uint32_t i = 0; i < 5; ++i) CHECK(van_codegen_word_state(u, i) == 2);
            CHECK(van_codegen_word_state(u, 5) == 0);
            CHECK(van_codegen_entry(u, 0) == 1);  // right after the header word
            CHECK(expect_list(c, n, 1, {
                "ADD_reg rd=0 rn=1 rm=2",
                "ADD_imm rd=16 rn=2 imm12=12", "AND_imm rd=16 rn=16 N=1 imms=55",
                "UBFM rd=17 rn=16 immr=12 imms=24", "ADD_reg rd=17 rn=23 rm=17 imm6=4",
                "LDP_x_off rt=30 rt2=17 rn=17", "SUB_reg rd=30 rn=16 rm=30", "ADD_imm rd=30 rn=30 imm12=3",
                "UBFM rd=30 rn=30 immr=12 imms=63", "CBNZ rt=30", "LDR_w_reg rt=0 rn=16 rm=17",
                "LDR_x_uimm rt=30 rn=20 imm12=6", "LDR_x_uimm rt=17 rn=20 imm12=7", "ADD_reg rd=16 rn=30 rm=17",
                "STR_x_uimm rt=16 rn=20 imm12=5",
                "AND_imm rd=16 rn=28", "CBNZ rt=16",
                "ADD_imm rd=16 rn=28 imm12=16", "AND_imm rd=16 rn=16", "LDP_x_off rt=30 rt2=17 rn=25 imm7=12",
                "SUB_reg rd=30 rn=16 rm=30", "TBNZ rt=30 b5=1 b40=31", "ADD_imm rd=30 rn=30 imm12=7",
                "UBFM rd=30 rn=30 immr=12",
                "CBNZ rt=30", "LDR_x_reg rt=8 rn=16 rm=17",
                "SUB_imm rd=26 rn=26 imm12=5",  // the block's charge, before its last (transfer) instruction
                "LDR_w_uimm rt=16 rn=25 imm12=0", "ORR_reg rd=16 rn=16 rm=26 shift=1 imm6=63", "CBNZ rt=16",
                "LDR_x_uimm rt=17 rn=25 imm12=64", "LDR_x_uimm rt=30 rn=17 imm12=0", "EOR_reg rd=30 rn=30 rm=15",
                "CBNZ rt=30", "LDP_x_off rt=30 rt2=27 rn=17 imm7=1", "SUB_imm rd=16 rn=17 imm12=32",
                "BFM rd=17 rn=16 immr=0 imms=9", "STR_x_uimm rt=17 rn=25 imm12=64", "RET rn=30"}));
            const van_codegen_stats* s = van_codegen_unit_stats(u);
            CHECK(s->covered == 5 && s->blocks == 1 && s->links == 0 && s->ics == 0);
            van_unit d;
            van_codegen_describe(u, c, &d);
            CHECK(d.abi == VAN_UNIT_ABI_VERSION && d.map_hash == VAN_RGN_MAP_HASH_PINNED);
            CHECK(d.profile_hash == van_unit_profile_hash());
            CHECK(d.index == van_code_hash(p.w, 1024));
            uint8_t dg[16];
            van_unit_digest(p.w, dg);
            CHECK(!std::memcmp(dg, d.digest, 16));
            // entries inside the block are stubs that credit the words before
            // them (the block's end charges it whole) through the unit's one
            // credit routine, saturating so that an unlimited budget
            // (INT64_MAX) never wraps
            size_t credit = 0;
            for (uint32_t i = 1; i < 5; ++i) {
                const uint32_t e = van_codegen_entry(u, i);
                CHECK(e > 1 && e + 2 < n);
                if (e > 1 && e + 2 < n) {
                    CHECK(expect_list(c, n, e, {"MOVZ rd=16 imm16=" + std::to_string(i), "BL"}));
                    const size_t r = branch_target(u, c, e + 1);
                    CHECK(!credit || r == credit);
                    credit = r;
                }
            }
            CHECK(credit > 1);
            if (credit > 1)
                CHECK(expect_list(c, n, credit, {"ADD_reg rd=16 rn=26 rm=16", "EOR_reg rd=17 rn=16 rm=26",
                                                 "BIC_reg rd=17 rn=17 rm=26", "TBNZ rt=17 b5=1 b40=31",
                                                 "ORR_reg rd=26 rn=31 rm=16", "RET rn=30"}));
            van_codegen_free(u);
        }
    }
    // ---- a rare block (VAN_CODEGEN_F_EVERY_START: outside the hints' straight-line extents) in the cold
    // part: it charges its words like any block, and falls through into the hot block after it by a B
    // (a relocation) ----
    {
        Page p;
        p.w[0] = 0xB5000060u;  // cbnz x0, word 3
        p.w[1] = 0x91000400u;  // add x0, x0, #1
        p.w[2] = 0xD65F03C0u;  // ret: the hint's extent ends here
        p.w[3] = 0x91000821u;  // add x1, x1, #2   rare
        p.w[4] = 0x91000C42u;  // add x2, x2, #3   rare, falls through into word 5
        p.w[5] = 0x91001063u;  // add x3, x3, #4   a hint: hot
        p.w[6] = 0xD65F03C0u;  // ret
        const uint16_t hints[] = {0, 5};
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, hints, 2, VAN_UNIT_MAP_PINNED,
                                                   VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_EVERY_START, &err);
        CHECK(u && err == 0);
        if (u) {
            const uint32_t* c = van_codegen_code(u);
            const size_t n = van_codegen_code_size(u) / 4, hot = van_codegen_hot_size(u) / 4;
            for (uint32_t i : {0u, 1u, 2u, 5u, 6u}) CHECK(van_codegen_word_cold(u, i) == 0);
            for (uint32_t i : {0u, 1u, 5u}) CHECK(van_codegen_entry(u, i) < hot);  // block starts (an entry inside a block is a stub)
            for (uint32_t i : {3u, 4u}) CHECK(van_codegen_word_cold(u, i) == 1 && van_codegen_entry(u, i) >= hot);
            CHECK(van_codegen_unit_stats(u)->rare_words == 2);
            const size_t r = van_codegen_entry(u, 3);
            CHECK(r == hot);  // the rare stream starts the cold part
            const bool listed = expect_list(c, n, r, {"ADD_imm rd=1 rn=1 imm12=2", "ADD_imm rd=2 rn=2 imm12=3",
                                                      "SUB_imm rd=26 rn=26 imm12=2", "B"});
            CHECK(listed);
            if (listed) CHECK(branch_target(u, c, r + 3) == van_codegen_entry(u, 5));
            // the B is a relocation, and so is the cbnz's veneer in the hot part's island
            size_t nr = 0;
            const uint32_t* rel = van_codegen_relocs(u, &nr);
            bool fall = false;
            for (size_t k = 0; k < nr; ++k) fall = fall || rel[k] == r + 3;
            CHECK(fall && nr >= 2);
            // the hot block before it: the cbnz to the rare block goes through a veneer
            const bool cbnz = expect_list(c, n, 1, {"SUB_imm rd=26 rn=26 imm12=1", "CBNZ rt=0"});
            CHECK(cbnz);
            if (cbnz) CHECK(branch_target(u, c, 2) == r);
            van_codegen_free(u);
        }
        // without the flag (sampled hints) the block is hot: only landing pads' blocks are rare
        u = van_codegen_generate(p.w, hints, 2, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u);
        if (u) {
            CHECK(van_codegen_unit_stats(u)->rare_words == 0 && van_codegen_word_cold(u, 3) == 0);
            van_codegen_free(u);
        }
    }
    // ---- the state map: every register through van_cpu_state ----
    {
        Page p;
        p.w[0] = 0x8B020020u;  // add x0, x1, x2
        p.w[1] = 0xD65F03C0u;  // ret
        const uint16_t hint = 0;
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, &hint, 1, VAN_UNIT_MAP_STATE, VAN_CODEGEN_F_LINT, &err);
        CHECK(u);
        if (u) {
            CHECK(expect_list(van_codegen_code(u), van_codegen_code_size(u) / 4, 1, {
                "LDR_x_uimm rt=0 rn=20 imm12=1", "LDR_x_uimm rt=1 rn=20 imm12=2",
                "ADD_reg rd=2 rn=0 rm=1", "STR_x_uimm rt=2 rn=20 imm12=0", "SUB_imm rd=26 imm12=2"}));
            van_unit d;
            van_codegen_describe(u, van_codegen_code(u), &d);
            CHECK(d.map == VAN_UNIT_MAP_STATE && d.map_hash == VAN_RGN_MAP_HASH_STATE);
            van_codegen_free(u);
        }
    }
    // ---- links, exits and inline caches ----
    {
        Page p;
        p.w[0] = 0x94000400u;  // bl +0x1000 (next page)
        p.w[1] = 0x54000041u;  // b.ne +8 (word 3)
        p.w[2] = 0xD61F0100u;  // br x8
        p.w[3] = 0x14000002u;  // b word 5 (UDF: uncovered)
        p.w[4] = 0xD4000001u;  // svc #0 (not reached)
        p.w[5] = 0x00000000u;  // udf
        p.w[1023] = 0x8B020020u;  // add x0, x1, x2: falls into the next page
        const uint16_t hints[] = {0, 1023};
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, hints, 2, VAN_UNIT_MAP_PINNED, VAN_CODEGEN_F_LINT, &err);
        CHECK(u);
        if (u) {
            van_unit d;
            van_codegen_describe(u, van_codegen_code(u), &d);
            CHECK_EQ(d.nlinks, 1);  // bl target = fall-through at the page end (one slot)
            CHECK_EQ(d.nics, 1);    // br x8
            bool bl_link = false, end_link = false, step5 = false;
            for (uint32_t k = 0; k < d.nlinks; ++k) {
                CHECK(d.links[k].exit < d.nexits);
                if (d.links[k].exit < d.nexits) {
                    CHECK(d.exits[d.links[k].exit].target == d.links[k].target);
                    CHECK(d.exits[d.links[k].exit].mode == VAN_UNIT_EXIT_BLOCK);
                }
                bl_link |= d.links[k].target == 0x1000;
                end_link |= d.links[k].target == 0x1000 && k == 0;
            }
            for (uint32_t e = 0; e < d.nexits; ++e)
                step5 |= d.exits[e].target == 20 && d.exits[e].mode == VAN_UNIT_EXIT_STEP;
            CHECK(bl_link && step5);
            (void)end_link;
            // the fall-through at the page end polls with word 1024 (word 1023
            // has run), never 1023: `movz w17, #1024` before the RH_POLL tail
            const uint32_t* c = van_codegen_code(u);
            const size_t nw = van_codegen_code_size(u) / 4;
            const uint32_t ldr_poll = 0xF9400000u | ((uint32_t(VAN_RGN_VC_RH + 8 * VAN_RGN_RH_POLL) / 8) << 10) |
                                      (25u << 5) | 16u;  // ldr x16, [x25, #VC_RH + 8 * RH_POLL]
            bool poll1024 = false, poll1023 = false;
            for (size_t k = 0; k + 1 < nw; ++k) {
                if (c[k + 1] != ldr_poll) continue;
                poll1024 |= c[k] == (0x52800000u | (1024u << 5) | 17u);
                poll1023 |= c[k] == (0x52800000u | (1023u << 5) | 17u);
            }
            CHECK(poll1024 && !poll1023);
            CHECK(van_codegen_word_state(u, 4) == 0 && van_codegen_word_state(u, 5) == 1);
            CHECK(van_codegen_word_state(u, 1023) == 2);
            for (uint32_t i = 0; i < 1024; ++i)
                CHECK((d.entries[i] != 0) == (van_codegen_word_state(u, i) == 2) && d.entries[i] >= 0 &&
                      uint64_t(d.entries[i]) * 4 < d.code_size + d.cold_size);
            // br x8: the site's IC; on a miss an empty slot (its pc VAN_RGN_NO_PC) goes to the
            // resolver before the native table, a filled one to the table
            size_t at = van_codegen_entry(u, 2);
            while (at + 1 < nw && !(c[at] == 0xCA1003DEu && (c[at + 1] & 0xFF00001Fu) == 0xB500001Eu)) ++at;
            CHECK(at + 1 < nw);  // eor x30, x30, x16; cbnz x30, miss
            if (at + 1 < nw) {
                const size_t miss = branch_target(u, c, at + 1);
                CHECK(expect_list(c, nw, miss, {"EOR_reg rd=30 rn=30 rm=16", "ADD_imm rd=30 rn=30 imm12=4",
                                                "EOR_imm rd=30 rn=30 N=1 immr=8 imms=0", "CBZ rt=30",
                                                "EOR_reg rd=17 rn=16 rm=16"}));
                const size_t res = branch_target(u, c, miss + 3);
                CHECK(expect_list(c, nw, res, {"ADD_imm rd=17 rn=27", "LDR_x_uimm rt=30 rn=25 imm12=" +
                                                   std::to_string((VAN_RGN_VC_RH + 8 * VAN_RGN_RH_RESOLVE) / 8),
                                               "BLR rn=30", "CBZ rt=17"}));
            }
            van_codegen_free(u);
        }
    }
    // ---- more link slots than one ADD immediate reaches (slot 248 and up) ----
    {
        Page p;
        std::vector<uint16_t> hints;
        for (uint32_t i = 0; i < 600; ++i) {
            p.w[i] = 0x14000000u | 0x800u;  // b +0x2000: another page, a distinct target per word
            hints.push_back(uint16_t(i));
        }
        int err = 0;
        van_codegen_unit* u = van_codegen_generate(p.w, hints.data(), hints.size(), VAN_UNIT_MAP_PINNED,
                                                   VAN_CODEGEN_F_LINT, &err);
        CHECK(u);
        if (u) {
            van_unit d;
            van_codegen_describe(u, van_codegen_code(u), &d);
            CHECK_EQ(d.nlinks, 600);
            // the last link's slot: add x17, x27, #hi, lsl #12; add x17, x17, #lo; ldp x16, x27, [x17]
            const uint32_t* c = van_codegen_code(u);
            const uint32_t e = van_codegen_entry(u, 599);
            const uint32_t off = VAN_RGN_BND_LINK(599);
            CHECK(expect_list(c, van_codegen_code_size(u) / 4, e + 4, {
                "ADD_imm rd=17 rn=27 sh=1 imm12=" + std::to_string(off >> 12),
                "ADD_imm rd=17 rn=17 sh=0 imm12=" + std::to_string(off & 0xfff), "LDP_x_off rt=16 rt2=27 rn=17",
                "BR rn=16"}));
            van_codegen_free(u);
        }
    }
    // ---- a page of long merged runs, every word an entry: each run has one
    // member-by-member path (its size grows with the run, not with the run's
    // entries times its length) ----
    {
        Page p;
        std::vector<uint16_t> hints;
        for (uint32_t i = 0; i < 1023; ++i) {
            // runs of 32 loads of 8 bytes from x1 (a 256-byte window), then an ADD that ends each
            p.w[i] = i % 33 == 32 ? 0x8b020000u : 0xf8400020u | ((8 * (i % 33)) << 12);  // ldur x0, [x1, #8k]
        }
        p.w[1023] = 0xd65f03c0u;  // ret
        hints.push_back(0);  // one basic block
        for (uint32_t map : {uint32_t(VAN_UNIT_MAP_PINNED), uint32_t(VAN_UNIT_MAP_STATE)}) {
            int err = 0;
            van_codegen_unit* u = van_codegen_generate(p.w, hints.data(), hints.size(), map, VAN_CODEGEN_F_LINT, &err);
            CHECK(u);
            if (u) {
                CHECK(van_codegen_unit_stats(u)->merged_accesses >= 31 * 30);
                std::printf("merged-run page (map %u): %zu bytes of code\n", map, van_codegen_code_size(u));
                van_codegen_free(u);
            }
        }
    }
    // ---- the lint over pages of random words (every word a hint) ----
    {
        uint64_t x = 0x243f6a8885a308d3ull;
        std::vector<uint16_t> all(1024);
        for (uint32_t i = 0; i < 1024; ++i) all[i] = uint16_t(i);
        uint64_t covered = 0, units = 0;
        for (int it = 0; it < 64; ++it) {
            Page p;
            for (uint32_t i = 0; i < 1024; ++i) {
                x ^= x << 13;
                x ^= x >> 7;
                x ^= x << 17;
                p.w[i] = uint32_t(x >> 16);
            }
            for (uint32_t map : {VAN_UNIT_MAP_PINNED, VAN_UNIT_MAP_STATE}) {
                int err = 0;
                van_codegen_unit* u = van_codegen_generate(p.w, all.data(), all.size(), map, VAN_CODEGEN_F_LINT, &err);
                CHECK(u || err == VAN_CODEGEN_E_EMPTY);
                if (!u) continue;
                ++units;
                covered += van_codegen_unit_stats(u)->covered;
                van_codegen_free(u);
            }
        }
        CHECK(units > 100 && covered > 1000);
    }
}
