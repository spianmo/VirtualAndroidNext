// SPDX-License-Identifier: GPL-2.0-or-later
//
// Recursive descent over one guest page: from the entry hints and the
// page's landing pads (function starts), decode with the
// engine's decoder, follow direct control flow inside the page and stop at the
// page end (abi.md §5, §7). The result is per word: reached, covered (the unit
// implements it), the basic block starts and their charges (§13).
#include <vector>

#include "gen.h"

namespace van::cg {

namespace {

void classify(Insn& i, uint32_t word) {
    i.f = decode(i.w);
    i.cls = Cls::kNone;
    i.flow = Flow::kNext;
    if (!i.f || i.f->status != FormStatus::Impl) return;
    if (classify_int(i) || classify_branch(i, word) || classify_mem(i) || classify_atomic(i) ||
        classify_sys(i) || classify_fp(i))
        return;
    i.cls = Cls::kNone;
}

bool falls_through(const Insn& i) {
    switch (i.flow) {
    case Flow::kJump:
    case Flow::kInd: return false;
    default: return true;
    }
}

}  // namespace

// An indirect branch's landing pad (BTI c, j, jc; PACIASP, PACIBSP): a
// function start a profile may not have seen.
bool landing_pad(uint32_t w) { return (w & 0xFFFFFF3Fu) == 0xD503241Fu || w == 0xD503233Fu || w == 0xD503237Fu; }

void descend(Gen& g, const uint16_t* hints, size_t nhints) {
    std::vector<uint32_t> work;
    for (size_t k = 0; k < nhints; ++k) {
        if (hints[k] >= kWords) continue;
        g.in[hints[k]].hint = true;
        g.in[hints[k]].profiled = true;
        work.push_back(hints[k]);
    }
    if (!work.empty() && !(g.flags & VAN_CODEGEN_F_NO_PADS))
        for (uint32_t w = 0; w < kWords; ++w)
            if (landing_pad(g.words[w]) && !g.in[w].hint) {
                g.in[w].hint = true;
                work.push_back(w);
            }
    for (uint32_t w = 0; w < kWords; ++w) g.in[w].w = g.words[w];
    while (!work.empty()) {
        const uint32_t w = work.back();
        work.pop_back();
        Insn& i = g.in[w];
        if (i.reached) continue;
        i.reached = true;
        classify(i, w);
        if (g.flags & VAN_CODEGEN_F_NO_FP)
            if (i.cls == Cls::kFp || i.cls == Cls::kFpMem) i.cls = Cls::kNone;
        if (i.cls == Cls::kNone) continue;
        i.covered = true;
        auto push = [&](int64_t t) {
            if (t >= 0 && t < 4096 && !(t & 3)) work.push_back(uint32_t(t / 4));
        };
        if (falls_through(i) && w + 1 < kWords) work.push_back(w + 1);
        if (i.flow == Flow::kCond || i.flow == Flow::kJump || i.flow == Flow::kCall) push(i.target);
    }
    // basic block starts
    for (uint32_t w = 0; w < kWords; ++w) {
        Insn& i = g.in[w];
        if (!i.covered) continue;
        if (i.hint || w == 0 || !g.in[w - 1].covered) i.start = true;
        if (w > 0 && g.in[w - 1].covered && g.in[w - 1].flow != Flow::kNext) i.start = true;
        if (i.flow == Flow::kCond || i.flow == Flow::kJump || i.flow == Flow::kCall) {
            const int32_t t = i.target;
            if (t >= 0 && t < 4096 && g.in[t / 4].covered) g.in[t / 4].start = true;
        }
    }
    for (uint32_t w = 0; w < kWords; ++w) {
        Insn& i = g.in[w];
        g.st.reached += i.reached;
        if (!i.covered) continue;
        g.st.covered++;
        g.st.covered_by_class[uint32_t(i.cls)]++;
        if (!i.start) continue;
        g.st.blocks++;
        uint32_t n = 1, j = w;
        while (g.in[j].flow == Flow::kNext && j + 1 < kWords && g.in[j + 1].covered && !g.in[j + 1].start) {
            ++j;
            ++n;
        }
        i.charge = uint16_t(n);
    }
}

void plan_rare(Gen& g) {
    if (g.flags & VAN_CODEGEN_F_NO_RARE) return;
    bool hot[kWords] = {};
    std::vector<uint32_t> work;
    for (uint32_t w = 0; w < kWords; ++w)
        if (g.in[w].profiled && g.in[w].covered) work.push_back(w);
    if (work.empty()) return;
    if (g.flags & VAN_CODEGEN_F_EVERY_START) {
        // the engine's block from each hint (engine/README.md: it ends at an
        // unconditional branch, a call, an exception or an ISB, or after 256
        // instructions; conditional branches fall through inline)
        for (uint32_t h : work)
            for (uint32_t w = h, n = 0; w < kWords && g.in[w].covered && n < 256; ++w, ++n) {
                hot[w] = true;
                if (g.in[w].flow != Flow::kNext && g.in[w].flow != Flow::kCond) break;
            }
    } else {
        // what the descent reaches from the hints (not from landing pads)
        while (!work.empty()) {
            const uint32_t w = work.back();
            work.pop_back();
            const Insn& i = g.in[w];
            if (hot[w] || !i.covered) continue;
            hot[w] = true;
            if (falls_through(i) && w + 1 < kWords) work.push_back(w + 1);
            if ((i.flow == Flow::kCond || i.flow == Flow::kJump || i.flow == Flow::kCall) && i.target >= 0 &&
                i.target < 4096)
                work.push_back(uint32_t(i.target / 4));
        }
    }
    // a basic block is hot when any of its words is
    for (uint32_t w = 0; w < kWords;) {
        if (!g.in[w].covered || !g.in[w].start) {
            ++w;
            continue;
        }
        const uint32_t end = w + g.in[w].charge;
        bool any = false;
        for (uint32_t j = w; j < end; ++j) any = any || hot[j];
        for (uint32_t j = w; j < end; ++j) g.in[j].rare = !any;
        g.st.rare_words += any ? 0 : end - w;
        w = end;
    }
}

}  // namespace van::cg
