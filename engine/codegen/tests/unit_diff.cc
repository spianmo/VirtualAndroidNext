// SPDX-License-Identifier: GPL-2.0-or-later
//
// Differential test of generated units against the gadgets: the sequences of
// engine-native-diff's classes (its generators, compiled in from
// engine/tests/native_diff.cc) run once on the engine's gadgets alone and
// once with units generated for their code pages (both register maps), from
// the same register, flag, FP and memory state. X and V registers, SP, NZCV,
// FPCR, FPSR, TPIDR_EL0, the data window, the exit kind, its PC and fault
// address must match.
//
// Unit code runs on the stand-in region runtime (standin.h); at every exit
// the run continues on gadgets for one block (van_run with a budget of one
// block) and re-enters unit code at the next covered PC, as the engine's exit
// blocks do. Variants per case: warm TLBs, every entry with empty TLBs (every
// access misses), a pending bit and a negative budget at the first poll, and
// an entry at a random covered word of the sequence (entry stubs). Besides
// engine-native-diff's classes, vcall (unit_classes.h: V registers across
// guest calls). The stand-in's helpers clobber the host V registers a callee
// may (vclobber.h).
//
//   unit_diff [--cases N] [--seed S] [--class NAME] [--map pinned|state|both] [--verbose]
#define main native_diff_main
#include "../../tests/native_diff.cc"
#undef main

#include <memory>

#include "standin.h"
#include "unit_classes.h"
#include "van/codegen.h"

namespace {

constexpr uint64_t kMixedLimit = 400000;  // transitions per mixed run

struct Outcome {
    van_cpu_state st;
    van_exit ex;
    uint32_t kind = 0;
    bool finished = true;
    std::vector<uint8_t> mem;
};

// Whether a gadget block from pc (up to 256 words, not past its page) may
// run an exclusive or CLREX.
bool block_has_exclusive(const uint8_t* code_copy, uint64_t code_va, uint64_t pc) {
    for (uint64_t p = pc, n = 0; n < 256; p += 4, ++n) {
        if (p < code_va || p - code_va + 4 > kCodeSize) return false;
        uint32_t w;
        std::memcpy(&w, code_copy + (p - code_va), 4);
        const van::FormDesc* f = van::decode(w);
        if (f && (!std::strcmp(f->cls, "atomic") || !std::strcmp(f->name, "CLREX"))) return true;
        if (((p + 4) & 0xfff) == 0) break;
    }
    return false;
}

struct Diff {
    van_cpu* cpu;
    van_aspace* as;
    const char* cls;
    bool verbose;
    uint64_t mismatches = 0, cases = 0, runs = 0, unfinished = 0, entries = 0;
    uint64_t covered = 0, reached = 0, words_hot = 0, words_cold = 0, unit_count = 0, rare = 0;
    uint64_t lint_errors = 0, gen_errors = 0;

    // the engine alone, from st at pc
    uint32_t gadgets(van_cpu_state* st, van_exit* ex, uint64_t budget) {
        uint32_t kind = van_run(cpu, st, budget, ex);
        while (kind == VAN_EXIT_SYSCALL && !std::strcmp(cls, "svc") && st->x[8] == kLinuxGetpid) {
            st->x[0] = uint64_t(getpid());
            kind = van_run(cpu, st, budget, ex);
        }
        return kind;
    }

    Outcome reference(const van_cpu_state& init) {
        Outcome o;
        o.st = init;
        van_aspace_invalidate_all(as);
        o.kind = gadgets(&o.st, &o.ex, kEngineBudget);
        o.finished = o.kind != VAN_EXIT_BUDGET;
        o.mem.assign(g_ewin, g_ewin + kWin);
        return o;
    }

    // Units where covered, gadgets for one block elsewhere.
    Outcome mixed(standin::Runtime& rt, const van_cpu_state& init, int variant) {
        Outcome o;
        o.st = init;
        van_aspace_invalidate_all(as);
        // unit code runs with the case's instruction budget (a poll leaves
        // when it is spent: the run is unfinished, like the engine's)
        int64_t budget = variant == 3 ? 2 : int64_t(kEngineBudget);
        bool refilled = variant != 3;
        rt.set_pending(variant == 2 ? 1 : 0);
        const uint64_t code = reinterpret_cast<uint64_t>(g_code);
        for (uint64_t n = 0; n < kMixedLimit; ++n) {
            bool step = false;
            if (rt.covered(o.st.pc)) {
                if (variant == 1) rt.flush_tlb();
                ++entries;
                const standin::Result r = rt.run(&o.st, o.st.pc, &budget);
                if (r.tail == standin::Tail::kPoll) {
                    rt.set_pending(0);
                    if (budget < 0) {
                        if (refilled) break;
                        budget = int64_t(kEngineBudget);
                        refilled = true;
                    }
                    continue;
                }
                step = r.mode == VAN_UNIT_EXIT_STEP || r.tail == standin::Tail::kStep ||
                       r.tail == standin::Tail::kInsn;
                if (!step) continue;
            }
            // one gadget block from pc; the monitor survives it unless the
            // block may run an exclusive (van_run opens it at entry and exit)
            van::Monitor m = *van::monitor(&o.st);
            const bool excl = block_has_exclusive(g_copy, code, o.st.pc);
            o.kind = van_run(cpu, &o.st, 1, &o.ex);
            if (o.kind == VAN_EXIT_SYSCALL && !std::strcmp(cls, "svc") && o.st.x[8] == kLinuxGetpid) {
                o.st.x[0] = uint64_t(getpid());
                continue;
            }
            if (o.kind != VAN_EXIT_BUDGET) {
                o.mem.assign(g_ewin, g_ewin + kWin);
                return o;
            }
            if (!excl) *van::monitor(&o.st) = m;
        }
        o.finished = false;
        o.mem.assign(g_ewin, g_ewin + kWin);
        return o;
    }

    std::string compare(const Outcome& a, const Outcome& b) {
        char buf[256];
        if (!b.finished) {
            std::snprintf(buf, sizeof buf, "the gadgets finished (exit %u at %" PRIx64 "), units did not (at %" PRIx64 ")",
                          a.kind, a.ex.pc, b.st.pc);
            return buf;
        }
        if (a.kind != b.kind || a.ex.pc != b.ex.pc) {
            std::snprintf(buf, sizeof buf, "exit: gadgets %u at %" PRIx64 ", units %u at %" PRIx64, a.kind, a.ex.pc,
                          b.kind, b.ex.pc);
            return buf;
        }
        if (a.ex.fault_addr != b.ex.fault_addr || a.ex.access != b.ex.access || a.ex.fault != b.ex.fault ||
            a.ex.esr != b.ex.esr || a.ex.insn != b.ex.insn) {
            std::snprintf(buf, sizeof buf, "exit record: fault %" PRIx64 "/%" PRIx64 " esr %" PRIx64 "/%" PRIx64,
                          a.ex.fault_addr, b.ex.fault_addr, a.ex.esr, b.ex.esr);
            return buf;
        }
        for (int i = 0; i < 31; ++i)
            if (a.st.x[i] != b.st.x[i]) {
                std::snprintf(buf, sizeof buf, "x%d: gadgets %016" PRIx64 " units %016" PRIx64, i, a.st.x[i], b.st.x[i]);
                return buf;
            }
        if (a.st.sp != b.st.sp) return "sp differs";
        if (a.st.pc != b.st.pc) return "pc differs";
        if ((a.st.pstate & 0xf0000000u) != (b.st.pstate & 0xf0000000u)) {
            std::snprintf(buf, sizeof buf, "nzcv: gadgets %" PRIx64 " units %" PRIx64, a.st.pstate, b.st.pstate);
            return buf;
        }
        if (std::memcmp(a.st.v, b.st.v, sizeof a.st.v) != 0) return "V registers differ";
        if (a.st.fpcr != b.st.fpcr || a.st.fpsr != b.st.fpsr) {
            std::snprintf(buf, sizeof buf, "fpcr/fpsr: gadgets %x/%x units %x/%x", a.st.fpcr, a.st.fpsr, b.st.fpcr,
                          b.st.fpsr);
            return buf;
        }
        if (a.st.tpidr_el0 != b.st.tpidr_el0) return "tpidr_el0 differs";
        if (a.mem != b.mem) {
            for (size_t i = 0; i < kWin; ++i)
                if (a.mem[i] != b.mem[i]) {
                    std::snprintf(buf, sizeof buf, "memory at window+0x%zx: gadgets %02x units %02x", i, a.mem[i],
                                  b.mem[i]);
                    return buf;
                }
        }
        return {};
    }

    // Generates units for the sequence's code pages into rt. The pinned map's
    // units take their hints as every block start (VAN_CODEGEN_F_EVERY_START,
    // as the units tier), so the code after the first transfer is rare: the
    // cold part's guest code runs too.
    bool units(standin::Runtime& rt, uint32_t map, uint64_t seq_pc, uint64_t end_pc) {
        const uint32_t layout = map == VAN_UNIT_MAP_PINNED ? VAN_CODEGEN_F_EVERY_START : 0;
        const uint64_t code = reinterpret_cast<uint64_t>(g_code);
        for (uint64_t page = seq_pc & ~0xfffull; page <= (end_pc & ~0xfffull); page += 4096) {
            std::vector<uint16_t> hints;
            if (page == (seq_pc & ~0xfffull)) hints.push_back(uint16_t((seq_pc & 0xfff) / 4));
            else hints.push_back(0);
            int err = 0;
            van_codegen_unit* u = van_codegen_generate(g_copy + (page - code), hints.data(), hints.size(), map,
                                                       VAN_CODEGEN_F_LINT | layout, &err);
            if (!u) {
                if (err == VAN_CODEGEN_E_LINT) {
                    ++lint_errors;
                    return false;
                }
                if (err != VAN_CODEGEN_E_EMPTY) {
                    ++gen_errors;
                    return false;
                }
                continue;
            }
            const van_codegen_stats* s = van_codegen_unit_stats(u);
            covered += s->covered;
            reached += s->reached;
            words_hot += s->hot_words;
            words_cold += s->cold_words;
            rare += s->rare_words;
            ++unit_count;
            rt.add(page, u);
        }
        return true;
    }
};

}  // namespace

int main(int argc, char** argv) {
    uint64_t ncases = 300, seed = 1;
    const char* only = nullptr;
    const char* maps = "both";
    bool verbose = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--cases") && i + 1 < argc) ncases = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--seed") && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--class") && i + 1 < argc) only = argv[++i];
        else if (!std::strcmp(argv[i], "--map") && i + 1 < argc) maps = argv[++i];
        else if (!std::strcmp(argv[i], "--verbose")) verbose = true;
        else {
            std::fprintf(stderr, "usage: %s [--cases N] [--seed S] [--class NAME] [--map pinned|state|both] [--verbose]\n",
                         argv[0]);
            return 2;
        }
    }
    g_seed = seed;
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (!host_init()) {
        std::fprintf(stderr, "cannot map the test regions\n");
        return 1;
    }
    install_signals();
    if (std::getenv("VAN_UNIT_DUMP")) std::fprintf(stderr, "van_run at %p\n", reinterpret_cast<void*>(&van_run));
    van_engine* e = van_engine_create(nullptr);
    const van_mmu_ops ops{&provider};
    van_aspace* as = van_aspace_create(e, &ops, nullptr);
    van_cpu* cpu = van_cpu_create(e);
    van_cpu_set_aspace(cpu, as);
#if defined(__APPLE__)
    const bool host_linux = false;
#else
    const bool host_linux = true;
#endif
    struct Cls {
        const char* name;
        void (*gen)(Gen&);
    };
    static const Cls classes[] = {
        {"alu", [](Gen& g) { gen_alu(g, int(g.r.range(1, 32))); }},
        {"fuzz", [](Gen& g) { gen_fuzz(g, int(g.r.range(1, 16))); }},
        {"pcrel", [](Gen& g) { gen_pcrel(g, int(g.r.range(1, 12))); }},
        {"branch", [](Gen& g) { gen_branch(g, int(g.r.range(1, 24))); }},
        {"loop", [](Gen& g) { gen_loop(g, int(g.r.range(1, 12))); }},
        {"ldst", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 32)), false, false); }},
        {"fault", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 8)), true, false); }},
        {"align", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 4)), false, true); }},
        {"sys", [](Gen& g) { gen_sys(g, int(g.r.range(1, 24)), false); }},
        {"sys_tpidr", [](Gen& g) { gen_sys(g, int(g.r.range(1, 24)), true); }},
        {"exc", [](Gen& g) { gen_exc(g, int(g.r.range(0, 8))); }},
        {"simd", [](Gen& g) { gen_simd(g, int(g.r.range(1, 24))); }},
        {"simd_ldst", [](Gen& g) { gen_vldst(g, int(g.r.range(1, 24)), false); }},
        {"simd_fault", [](Gen& g) { gen_vldst(g, int(g.r.range(1, 6)), true); }},
        {"atomic", [](Gen& g) { gen_atomic(g, int(g.r.range(1, 24)), false); }},
        {"atomic_fault", [](Gen& g) { gen_atomic(g, int(g.r.range(1, 6)), true); }},
        {"excl", [](Gen& g) { gen_excl(g, int(g.r.range(1, 12)), false); }},
        {"svc", [](Gen& g) { gen_svc(g, int(g.r.range(1, 16))); }},
        {"pairs", [](Gen& g) { gen_pairs(g, int(g.r.range(1, 12))); }},
        {"vcall", [](Gen& g) { gen_vcall(g, int(g.r.range(1, 12))); }},
    };
    std::vector<uint32_t> map_list;
    if (!std::strcmp(maps, "pinned") || !std::strcmp(maps, "both")) map_list.push_back(VAN_UNIT_MAP_PINNED);
    if (!std::strcmp(maps, "state") || !std::strcmp(maps, "both")) map_list.push_back(VAN_UNIT_MAP_STATE);
    Rng pool_rng(seed ^ 0x5eed);
    int failed = 0;
    uint64_t total_mismatch = 0, total_rare = 0;
    for (const Cls& k : classes) {
        if (only && std::strcmp(only, k.name) != 0) continue;
        if (!host_linux && !std::strcmp(k.name, "svc")) continue;
        const char* cname = !std::strcmp(k.name, "sys_tpidr") ? "sys" : k.name;
        Diff d{cpu, as, cname, verbose};
        Rng r(seed * 1000003u + uint64_t(k.name[0]) * 31 + std::strlen(k.name) + 7);
        Rng mem_rng(seed * 77 + 1);
        Rng pick(seed * 13 + 5);
        for (uint64_t c = 0; c < ncases; ++c) {
            Gen g(r);
            k.gen(g);
            const size_t end = emit_case(g.c, pool_rng);
            const uint64_t seq_pc = reinterpret_cast<uint64_t>(g_code) + kSeqOff;
            const uint64_t end_pc = reinterpret_cast<uint64_t>(g_code) + end;
            std::vector<uint8_t> mem0(kWin);
            for (size_t i = 0; i < kWin; i += 8) {
                const uint64_t v = mem_rng.next();
                std::memcpy(mem0.data() + i, &v, 8);
            }
            van_cpu_state init;
            van_cpu_state_init(&init);
            for (int i = 0; i < 31; ++i) init.x[i] = g.c.init.x[i];
            init.sp = g.c.init.sp;
            init.pc = seq_pc;
            init.pstate = g.c.init.nzcv;
            init.fpcr = uint32_t(g.c.init.fpcr);
            init.fpsr = uint32_t(g.c.init.fpsr);
            init.tpidr_el0 = g.c.init.tpidr;
            init.tpidrro_el0 = 0;
            std::memcpy(init.v, g.c.init.v, sizeof init.v);
            ++d.cases;
            for (uint32_t map : map_list) {
                standin::Runtime rt(map, &ops, nullptr);
                if (!d.units(rt, map, seq_pc, end_pc)) {
                    std::fprintf(stderr, "GENERATION FAILED [%s] case %" PRIu64 " map %u\n", k.name, c + 1, map);
                    dump(g.c, end);
                    failed = 1;
                    continue;
                }
                // starting points: the sequence start, and a random covered word
                std::vector<uint64_t> starts{seq_pc};
                std::vector<uint64_t> cov;
                for (uint64_t p = seq_pc; p < end_pc; p += 4)
                    if (rt.covered(p)) cov.push_back(p);
                if (!cov.empty()) starts.push_back(cov[pick.below(cov.size())]);
                for (size_t si = 0; si < starts.size(); ++si) {
                    van_cpu_state s0 = init;
                    s0.pc = starts[si];
                    std::memcpy(g_ewin, mem0.data(), kWin);
                    const Outcome ref = d.reference(s0);
                    if (!ref.finished) {  // e.g. entered inside a loop whose counter is random
                        ++d.unfinished;
                        continue;
                    }
                    for (int variant = 0; variant < 4; ++variant) {
                        if (si > 0 && variant > 1) break;
                        std::memcpy(g_ewin, mem0.data(), kWin);
                        Outcome mix;
                        if (sigsetjmp(g_jb_engine, 1) == 0) {
                            g_in_engine = 1;
                            mix = d.mixed(rt, s0, variant);
                            g_in_engine = 0;
                        } else {
                            std::fprintf(stderr, "UNIT SIGNAL %d [%s] case %" PRIu64 " map %u variant %d at host pc %" PRIx64
                                         " (seed %" PRIu64 ")\n", int(g_engine_sig), k.name, c + 1, map, variant,
                                         uint64_t(g_engine_sig_pc), seed);
                            dump(g.c, end);
                            return 1;
                        }
                        ++d.runs;
                        if (!ref.finished) {
                            ++d.unfinished;
                            continue;
                        }
                        const std::string why = d.compare(ref, mix);
                        if (!why.empty()) {
                            ++d.mismatches;
                            if (d.mismatches <= 5 || verbose) {
                                std::fprintf(stderr, "MISMATCH [%s] case %" PRIu64 " map %u start +0x%" PRIx64
                                             " variant %d (seed %" PRIu64 "): %s\n", k.name, c + 1, map,
                                             starts[si] - seq_pc, variant, seed, why.c_str());
                                dump(g.c, end);
                            }
                        }
                    }
                }
            }
        }
        std::printf("%-12s cases %6" PRIu64 " runs %7" PRIu64 " unfinished %4" PRIu64 " units %6" PRIu64
                    " covered %5.1f%% rare %6" PRIu64 " host/guest %.2f+%.2f entries %8" PRIu64 " mismatches %" PRIu64
                    "\n",
                    k.name, d.cases, d.runs, d.unfinished, d.unit_count,
                    d.reached ? 100.0 * double(d.covered) / double(d.reached) : 0.0, d.rare,
                    d.covered ? double(d.words_hot) / double(d.covered) : 0.0,
                    d.covered ? double(d.words_cold) / double(d.covered) : 0.0, d.entries, d.mismatches);
        total_rare += d.rare;
        total_mismatch += d.mismatches;
        if (d.mismatches || d.lint_errors || d.gen_errors) failed = 1;
    }
    van_engine_destroy(e);
    // the pinned map's units have rare code (the cold part's guest code is checked)
    if (std::strcmp(maps, "state") != 0 && !only && total_rare == 0) {
        std::fprintf(stderr, "no rare code was generated\n");
        failed = 1;
    }
    std::printf("unit-diff: %s (%" PRIu64 " mismatches, %" PRIu64 " rare words)\n", failed ? "FAILED" : "ok",
                total_mismatch, total_rare);
    return failed;
}
