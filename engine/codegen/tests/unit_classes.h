// SPDX-License-Identifier: GPL-2.0-or-later
//
// Sequence classes both unit differential tests (codegen-diff, engine-unit-
// diff) run besides engine-native-diff's; included after native_diff.cc,
// whose generator helpers they use.
#pragma once

namespace {

// FP/SIMD values across guest calls: V registers written, a BL or an ADR +
// BLR to a callee placed after the sequence's main part that writes some of
// the same registers and loads through the bases (the fill helper runs inside
// it on a TLB miss), its RET, and reads and stores of those registers after
// the return. A unit that kept the caller's V registers held across the call
// would use its stale host copies: the callee wrote the state, and the
// helpers it called may have clobbered the host registers.
void gen_vcall(Gen& g, int n) {
    using namespace a64;
    Mem m;
    setup_bases(g, m, false);
    random_fp_state(g);
    g.avoid[30] = true;  // the return address stays for the callee's RET
    const uint32_t link = g.reg(false);  // BLR's target
    g.avoid[link] = true;
    auto vreg = [&] { return uint32_t(g.r.below(32)); };
    std::vector<uint32_t> regs;  // the V registers the case carries across its calls
    for (int k = 0, nk = int(g.r.range(1, 6)); k < nk; ++k) regs.push_back(vreg());
    auto pick = [&] { return regs[g.r.below(regs.size())]; };
    auto vop = [&](uint32_t d, uint32_t a, uint32_t b) -> uint32_t {
        switch (g.r.below(4)) {
        case 0: return 0x4EE08400u | (b << 16) | (a << 5) | d;  // add vd.2d, va.2d, vb.2d
        case 1: return 0x6E201C00u | (b << 16) | (a << 5) | d;  // eor vd.16b, va.16b, vb.16b
        case 2: return 0x1E602800u | (b << 16) | (a << 5) | d;  // fadd dd, da, db
        default: return 0x4EA01C00u | (a << 16) | (a << 5) | d;  // mov vd.16b, va.16b
        }
    };
    struct Fix {
        size_t word;
        size_t callee;
        bool adr;
    };
    std::vector<Fix> fixes;
    const size_t ncallee = size_t(g.r.range(1, 3));
    for (int i = 0; i < n && g.c.seq.size() < 300; ++i) {
        for (int k = 0, nk = int(g.r.range(1, 4)); k < nk; ++k) g.put(vop(pick(), pick(), vreg()));
        const size_t callee = size_t(g.r.below(ncallee));
        if (g.r.chance(50)) {
            fixes.push_back({g.c.seq.size(), callee, false});
            g.put(bl(0));
        } else {
            fixes.push_back({g.c.seq.size(), callee, true});
            g.put(adr(link, 0));
            g.put(blr(link));
        }
        for (int k = 0, nk = int(g.r.range(1, 4)); k < nk; ++k) {
            if (g.r.chance(25)) g.put(str_q(pick(), m.bases[0], 16 * uint32_t(g.r.below(64))));
            else g.put(vop(vreg(), pick(), pick()));
        }
    }
    const size_t skip = g.c.seq.size();
    g.put(b(0));  // over the callees to the sequence's end
    std::vector<size_t> callee_at;
    for (size_t c = 0; c < ncallee; ++c) {
        callee_at.push_back(g.c.seq.size());
        for (int k = 0, nk = int(g.r.range(1, 5)); k < nk; ++k) {
            switch (g.r.below(4)) {
            case 0: g.put(ldr_q(pick(), m.bases[0], 16 * uint32_t(g.r.below(64)))); break;
            case 1: g.put(ldr_u(3, g.reg(false), m.bases[1 + g.r.below(2)], 8 * uint32_t(g.r.below(256)))); break;
            default: g.put(vop(pick(), pick(), vreg())); break;
            }
        }
        g.put(ret());
    }
    g.c.seq[skip] = b(int32_t(g.c.seq.size() - skip));
    for (const Fix& f : fixes) {
        const int32_t delta = int32_t(callee_at[f.callee]) - int32_t(f.word);
        g.c.seq[f.word] = f.adr ? adr(link, delta * 4) : bl(delta);
    }
}

}  // namespace
