// SPDX-License-Identifier: GPL-2.0-or-later
//
// Units for the pages of a hot set, against the gadgets (abi.md §22): every
// page that holds a block of the set's hottest share (entries x words; 99.9 %
// by default) is read from the guest root, its words checked against the
// blocks' content hashes, and generated with both register maps from all of
// the set's block starts in it. The unit is registered with an engine of its
// own; from the page's block starts (the hottest first, at most --starts),
// with register states drawn per run (mostly pointers into a data window and
// a stack, some small and random values; half of the windows' doublewords
// point into them), the page runs on that engine and on one without units,
// warm and with the TLBs dropped first. The pages the code's ADR, ADRP and
// literal loads name are mapped as data like the windows. A gadget run that
// ends at a translation fault maps the page and runs again (a data page like
// the windows; a code page from the hot page's file at the same distance, so
// calls run their callees on gadgets and return), up to kLazyMax pages per
// hot page; a run ends at a fault on a page that cannot be mapped, an
// exception or the budget. Every run must end with the same exit and state,
// and a run from a covered word must enter the unit; runs ending at the
// budget on the gadgets are counted, not compared. Reports coverage,
// code size, host instructions per guest instruction (weighted by the hot
// set's counts), and the compared runs' lengths and ends, per map.
//
//   hotset_diff --hotset FILE --root DIR [--map pinned|state|both] [--states K] [--starts N]
//               [--shard I --shards N] [--max-pages N] [--min-share F] [--verbose]
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "../tools/hotset_pages.h"
#include "internal.h"
#include "van/codegen.h"
#include "van/engine.h"
#include "split_place.h"
#include "vclobber.h"

namespace {

constexpr uint64_t kCodeVa = 0x10000000;
constexpr uint64_t kDataVa = 0x20000000, kDataSize = 64 * 1024;
constexpr uint64_t kStackVa = 0x30000000, kStackSize = 32 * 1024;
constexpr uint64_t kBudget = 20000;
constexpr size_t kPcrelMax = 32;               // pages named by the code's pc-relative forms
constexpr size_t kLazyMax = 256;               // pages mapped after a fault, per hot page
constexpr size_t kExtraMax = kPcrelMax + kLazyMax;

struct Rng {
    uint64_t s;
    uint64_t next() {
        s ^= s << 13;
        s ^= s >> 7;
        s ^= s << 17;
        return s;
    }
    uint64_t below(uint64_t n) { return next() % n; }
};

// The pages outside the code page that its ADR, ADRP and literal loads
// name (at most kPcrelMax).
std::vector<uint64_t> pcrel_pages(const uint32_t* w) {
    std::vector<uint64_t> v;
    for (uint32_t i = 0; i < 1024; ++i) {
        const uint64_t pc = kCodeVa + 4ull * i;
        uint64_t t = 0;
        if ((w[i] & 0x1F000000u) == 0x10000000u) {  // ADR, ADRP
            const int64_t imm = int64_t(uint64_t(((w[i] >> 5) & 0x7FFFF) << 2 | ((w[i] >> 29) & 3)) << 43) >> 43;
            t = (w[i] & 0x80000000u) ? (pc & ~0xFFFull) + uint64_t(imm << 12) : pc + uint64_t(imm);
        } else if ((w[i] & 0x3B000000u) == 0x18000000u) {  // LDR (literal), LDRSW, PRFM, SIMD&FP
            t = pc + uint64_t(int64_t(uint64_t((w[i] >> 5) & 0x7FFFF) << 45) >> 43);
        } else {
            continue;
        }
        t &= ~0xFFFull;
        if (t == kCodeVa || (t >= kDataVa && t < kDataVa + kDataSize) || (t >= kStackVa && t < kStackVa + kStackSize))
            continue;
        if (std::find(v.begin(), v.end(), t) == v.end() && v.size() < kPcrelMax) v.push_back(t);
    }
    return v;
}

// ---- the address space of one page: the same VAs and host memory for both engines ----
alignas(4096) uint8_t g_code[4096];
std::vector<uint8_t> g_data(kDataSize), g_stack(kStackSize);
// The extra pages: their host memory (stable), their contents when mapped
// (filled once), and which data pages a write translation has reached since
// they were mapped (only those can have changed: the provider grants write
// access only to a write translation, so a page read only never enters a
// write TLB).
alignas(4096) uint8_t g_extra[kExtraMax][4096];
alignas(4096) uint8_t g_extra0[kExtraMax][4096];
uint64_t g_extra_va[kExtraMax];
bool g_extra_code[kExtraMax];  // a code page of the hot page's file (else data)
bool g_extra_wr[kExtraMax];
size_t g_nextra = 0;

// It clobbers the host V registers as any callee may (vclobber.h).
int provider(void*, uint64_t va, uint32_t access, van_page* out) {
    van_test::clobber_host_v();
    if (va == kCodeVa) {
        out->host = g_code;
        out->prot = VAN_PROT_READ | VAN_PROT_EXEC;
        return 0;
    }
    for (size_t i = 0; i < g_nextra; ++i)
        if (va == g_extra_va[i]) {
            out->host = g_extra[i];
            if (g_extra_code[i]) {
                out->prot = VAN_PROT_READ | VAN_PROT_EXEC;
            } else if (access & VAN_ACCESS_WRITE) {
                g_extra_wr[i] = true;
                out->prot = VAN_PROT_READ | VAN_PROT_WRITE;
            } else {
                out->prot = VAN_PROT_READ;
            }
            return 0;
        }
    if (va >= kDataVa && va < kDataVa + kDataSize) {
        out->host = g_data.data() + (va - kDataVa);
        out->prot = VAN_PROT_READ | VAN_PROT_WRITE;
        return 0;
    }
    if (va >= kStackVa && va < kStackVa + kStackSize) {
        out->host = g_stack.data() + (va - kStackVa);
        out->prot = VAN_PROT_READ | VAN_PROT_WRITE;
        return 0;
    }
    return -1;
}
const van_mmu_ops kOps{&provider};

struct Eng {
    van_engine* e;
    van_aspace* as;
    van_cpu* cpu;
    Eng() {
        e = van_engine_create(nullptr);
        as = van_aspace_create(e, &kOps, nullptr);
        cpu = van_cpu_create(e);
        van_cpu_set_aspace(cpu, as);
    }
    ~Eng() { van_engine_destroy(e); }
    Eng(const Eng&) = delete;
    Eng& operator=(const Eng&) = delete;
};

struct Outcome {
    van_cpu_state st;
    van_exit ex{};
    uint32_t kind = 0;
    uint64_t charged = 0, enters = 0;
    std::vector<uint8_t> data, stack;
    std::vector<std::pair<size_t, std::vector<uint8_t>>> extra;  // the writable extra pages after the run
};

Outcome run(Eng& g, const van_cpu_state& init, const std::vector<uint8_t>& d0, const std::vector<uint8_t>& s0,
            bool cold) {
    Outcome o;
    o.st = init;
    g_data = d0;
    g_stack = s0;
    for (size_t i = 0; i < g_nextra; ++i)
        if (g_extra_wr[i]) std::memcpy(g_extra[i], g_extra0[i], 4096);
    if (cold) van_cpu_flush_tlb(g.cpu);
    van_stats before{}, after{};
    van_cpu_get_stats(g.cpu, &before);
    o.kind = van_run(g.cpu, &o.st, kBudget, &o.ex);
    van_cpu_get_stats(g.cpu, &after);
    o.charged = after.insns_entered - before.insns_entered;
    o.enters = after.rgn_enters - before.rgn_enters;
    o.data = g_data;
    o.stack = g_stack;
    for (size_t i = 0; i < g_nextra; ++i)
        if (g_extra_wr[i]) o.extra.push_back({i, std::vector<uint8_t>(g_extra[i], g_extra[i] + 4096)});
    return o;
}

// An extra page's contents after a run (unchanged if it was not writable).
const uint8_t* extra_after(const Outcome& o, size_t i) {
    for (const auto& [k, v] : o.extra)
        if (k == i) return v.data();
    return g_extra0[i];
}

// Fills a window: half of its doublewords point into the data window or the
// stack (8-aligned), the rest are random.
void fill(Rng& rng, uint8_t* v, size_t n) {
    for (size_t i = 0; i + 8 <= n; i += 8) {
        const uint64_t c = rng.below(4);
        const uint64_t x = c == 0   ? kDataVa + (rng.below(kDataSize - 1024) & ~7ull)
                           : c == 1 ? kStackVa + (rng.below(kStackSize - 1024) & ~7ull)
                                    : rng.next();
        std::memcpy(v + i, &x, 8);
    }
}
void fill(Rng& rng, std::vector<uint8_t>& v) { fill(rng, v.data(), v.size()); }

// Maps extra page i at va: data filled like the windows, or a code page.
void map_extra(size_t i, uint64_t va, bool code, Rng& rng) {
    if (!code) fill(rng, g_extra0[i], 4096);
    std::memcpy(g_extra[i], g_extra0[i], 4096);
    g_extra_va[i] = va;
    g_extra_code[i] = code;
    g_extra_wr[i] = false;
}

// After a gadget run ended at translation fault ex, maps its page (data like
// the windows; code from the hot page's file at the same distance); false
// when it cannot (mapped already, out of slots, not in the file).
bool map_faulted(const van::hotset_pages::Set& set, const van::hotset_pages::Page& pg, const char* root,
                 const van_exit& ex, size_t lazy_base, Rng& rng) {
    if (ex.fault != VAN_FAULT_TRANSLATION || g_nextra >= lazy_base + kLazyMax || g_nextra >= kExtraMax) return false;
    const bool code = ex.access == VAN_ACCESS_EXEC;
    const uint64_t va = (code ? ex.fault_addr : ex.fault_addr & ((1ull << 56) - 1)) & ~0xFFFull;
    if (va == kCodeVa || (va >= kDataVa && va < kDataVa + kDataSize) || (va >= kStackVa && va < kStackVa + kStackSize))
        return false;
    for (size_t i = 0; i < g_nextra; ++i)
        if (g_extra_va[i] == va) return false;
    const size_t i = g_nextra;
    if (code) {
        const int64_t d = int64_t(va - kCodeVa);
        if (int64_t(pg.offset) + d < 0 ||
            !van::hotset_pages::read_page(set, pg.file, pg.offset + uint64_t(d), root, g_extra0[i]))
            return false;
    }
    map_extra(i, va, code, rng);
    g_nextra = i + 1;
    return true;
}

std::string compare(const Outcome& a, const Outcome& b) {
    char buf[256];
    if (a.kind != b.kind || a.ex.pc != b.ex.pc) {
        std::snprintf(buf, sizeof buf, "exit: gadgets %u at +0x%" PRIx64 ", units %u at +0x%" PRIx64, a.kind,
                      a.ex.pc - kCodeVa, b.kind, b.ex.pc - kCodeVa);
        return buf;
    }
    if (a.ex.fault_addr != b.ex.fault_addr || a.ex.esr != b.ex.esr || a.ex.access != b.ex.access ||
        a.ex.insn != b.ex.insn || a.ex.fault != b.ex.fault)
        return "exit record differs";
    for (int i = 0; i < 31; ++i)
        if (a.st.x[i] != b.st.x[i]) {
            std::snprintf(buf, sizeof buf, "x%d: gadgets %016" PRIx64 " units %016" PRIx64, i, a.st.x[i], b.st.x[i]);
            return buf;
        }
    if (a.st.sp != b.st.sp) return "sp differs";
    if (a.st.pc != b.st.pc) return "pc differs";
    if ((a.st.pstate & 0xf0000000u) != (b.st.pstate & 0xf0000000u)) return "nzcv differs";
    if (std::memcmp(a.st.v, b.st.v, sizeof a.st.v)) return "V registers differ";
    if (a.st.fpcr != b.st.fpcr || a.st.fpsr != b.st.fpsr) return "fpcr/fpsr differ";
    if (a.st.tpidr_el0 != b.st.tpidr_el0) return "tpidr differs";
    if (a.data != b.data) return "data window differs";
    if (a.stack != b.stack) return "stack differs";
    for (size_t i = 0; i < g_nextra; ++i)
        if (!g_extra_code[i] && std::memcmp(extra_after(a, i), extra_after(b, i), 4096))
            return "an extra data page differs";
    return {};
}

struct MapTotals {
    uint64_t units = 0, reached = 0, covered = 0, code_bytes = 0, hot = 0, cold = 0, merged = 0;
    double w_cov = 0, w_host = 0;
    uint64_t runs = 0, mismatches = 0, budget = 0, enters = 0, exits = 0, steps = 0, polls = 0, fills = 0;
    uint64_t covered_starts = 0, not_entered = 0;
    uint64_t by_class[VAN_CODEGEN_CLASSES] = {};
    // compared runs by the gadgets' charged instructions (<= 1, 4, 16, 64, 256, 1024, 4096, more) and by
    // their end: leaving the page, a data fault, SVC, another exit
    uint64_t len[8] = {}, leave = 0, dfault = 0, svc = 0, other = 0;
};
int len_bucket(uint64_t n) {
    int b = 0;
    for (uint64_t lim = 1; b < 7 && n > lim; lim *= 4) ++b;
    return b;
}

}  // namespace

int main(int argc, char** argv) {
    const char* hotset = nullptr;
    const char* root = nullptr;
    const char* maps = "both";
    uint64_t states = 2, starts_max = 24, shard = 0, shards = 1, max_pages = UINT64_MAX;
    double min_share = 0.999;
    bool verbose = false;
    for (int i = 1; i < argc; ++i) {
        auto arg = [&](const char* n) { return !std::strcmp(argv[i], n) && i + 1 < argc; };
        if (arg("--hotset")) hotset = argv[++i];
        else if (arg("--root")) root = argv[++i];
        else if (arg("--map")) maps = argv[++i];
        else if (arg("--states")) states = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--starts")) starts_max = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--shard")) shard = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--shards")) shards = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--max-pages")) max_pages = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--min-share")) min_share = std::strtod(argv[++i], nullptr);
        else if (!std::strcmp(argv[i], "--verbose")) verbose = true;
        else {
            std::fprintf(stderr, "usage: %s --hotset FILE --root DIR [--map pinned|state|both] [--states K] "
                                 "[--starts N] [--shard I --shards N] [--max-pages N] [--min-share F] [--verbose]\n",
                         argv[0]);
            return 2;
        }
    }
    if (!hotset || !root || !shards || shard >= shards) {
        std::fprintf(stderr, "hotset_diff: --hotset and --root are required\n");
        return 2;
    }
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    // ---- the hot set ----
    van::hotset_pages::Set set;
    if (!van::hotset_pages::read(hotset, min_share, &set)) {
        std::fprintf(stderr, "cannot read %s\n", hotset);
        return 1;
    }
    double w_sel = 0;
    for (const auto& pg : set.pages) w_sel += pg.weight;
    std::printf("hotset: %zu file-backed blocks, %" PRIu64 " anonymous; %zu pages hold %.1f%% of the file-backed "
                "weight (%.1f%% with the rest of their pages; file-backed = %.1f%% of all)\n",
                set.blocks.size(), set.anonymous, set.pages.size(), 100.0 * min_share, 100.0 * w_sel / set.weight_files,
                100.0 * set.weight_files / set.weight_all);

    std::vector<uint32_t> map_list;
    if (!std::strcmp(maps, "pinned") || !std::strcmp(maps, "both")) map_list.push_back(VAN_UNIT_MAP_PINNED);
    if (!std::strcmp(maps, "state") || !std::strcmp(maps, "both")) map_list.push_back(VAN_UNIT_MAP_STATE);
    MapTotals mt[2];
    uint64_t npages = 0, pages_bad = 0, words_bad = 0, gen_failed = 0, reg_failed = 0;
    double w_pages = 0;
    std::map<std::string, double> uncovered;  // form -> weight (pinned map)
    Eng ref;
    Rng rng{0x9e3779b97f4a7c15ull ^ (shard * 0x1000193)};
    std::vector<uint8_t> data0(kDataSize), stack0(kStackSize);
    uint64_t done = 0, extra_pages = 0, lazy_pages = 0;
    for (size_t pi = 0; pi < set.pages.size() && done < max_pages; ++pi) {
        if (pi % shards != shard) continue;
        ++done;
        const van::hotset_pages::Page& pg = set.pages[pi];
        std::vector<uint16_t> hints;
        std::string name;
        if (!van::hotset_pages::load(set, pg, root, g_code, &hints, &words_bad, &name) || hints.empty()) {
            ++pages_bad;
            continue;
        }
        static const bool trace = std::getenv("VAN_HOTSET_TRACE") != nullptr;
        if (trace) std::fprintf(stderr, "page %s+0x%" PRIx64 "\n", name.c_str(), pg.offset);
        const uint32_t* words = reinterpret_cast<const uint32_t*>(g_code);
        // the reference's translations of the last page's code pages go with
        // them (their host pages are reused)
        for (size_t i = 0; i < g_nextra; ++i)
            if (g_extra_code[i]) van_engine_invalidate_code(ref.e, g_extra[i], 4096);
        const std::vector<uint64_t> extra = pcrel_pages(words);
        g_nextra = extra.size();
        const size_t lazy_base = g_nextra;
        for (size_t i = 0; i < g_nextra; ++i) map_extra(i, extra[i], false, rng);
        extra_pages += g_nextra;
        van_engine_invalidate_code(ref.e, g_code, sizeof g_code);
        van_aspace_invalidate_all(ref.as);  // and its TLBs: the extra pages changed
        ++npages;
        w_pages += pg.weight;
        for (size_t mi = 0; mi < map_list.size(); ++mi) {
            const uint32_t map = map_list[mi];
            MapTotals& T = mt[map == VAN_UNIT_MAP_PINNED ? 0 : 1];
            int err = 0;
            van_codegen_unit* u = van_codegen_generate(g_code, hints.data(), hints.size(), map,
                                                       VAN_CODEGEN_F_LINT | VAN_CODEGEN_F_EVERY_START, &err);
            if (!u) {
                if (err != VAN_CODEGEN_E_EMPTY) {
                    std::fprintf(stderr, "GENERATION FAILED %s+0x%" PRIx64 " map %u: %d\n", name.c_str(),
                                 pg.offset, map, err);
                    std::fprintf(stderr, "  hints:");
                    for (uint16_t h : hints) std::fprintf(stderr, " %u", h);
                    std::fprintf(stderr, "\n");
                    ++gen_failed;
                }
                continue;
            }
            const van_codegen_stats* s = van_codegen_unit_stats(u);
            T.units++;
            T.covered += s->covered;
            T.reached += s->reached;
            T.code_bytes += van_codegen_code_size(u);
            T.hot += s->hot_words;
            T.cold += s->cold_words;
            T.merged += s->merged_accesses;
            for (int c = 0; c < VAN_CODEGEN_CLASSES; ++c) T.by_class[c] += s->covered_by_class[c];
            for (size_t bi : pg.blocks) {
                const van::hotset_pages::Block& b = set.blocks[bi];
                const uint32_t w0 = uint32_t((b.offset & 0xfff) / 4);
                for (uint32_t k = 0; k < b.nwords; ++k) {
                    const double wt = double(b.count);
                    if (van_codegen_word_state(u, w0 + k) == 2) {
                        T.w_cov += wt;
                        T.w_host += wt * van_codegen_word_size(u, w0 + k);
                    } else if (map == VAN_UNIT_MAP_PINNED) {
                        const van::FormDesc* fd2 = van::decode(words[w0 + k]);
                        uncovered[fd2 ? fd2->name : "unallocated"] += wt;
                    }
                }
            }
            // the unit's engine
            // its parts placed apart (split_place.h), the cold part first for every other page
            van_jit_arena* arena =
                van_jit_arena_create(van::cg::test::split_arena_bytes(1, van_codegen_code_size(u)));
            van_unit d;
            if (!arena || !van::cg::test::place_apart(arena, u, pi & 1, &d) || van_jit_arena_seal(arena) != 0) {
                ++reg_failed;
                van_jit_arena_destroy(arena);
                van_codegen_free(u);
                continue;
            }
            uint64_t handle = 0;
            {
                Eng ue;
                if (van_engine_register_units(ue.e, &d, 1, &handle) != 0) {
                    ++reg_failed;
                } else {
                    van_stats before{};
                    van_cpu_get_stats(ue.cpu, &before);
                    const size_t ns = std::min<size_t>(hints.size(), starts_max);
                    for (size_t h = 0; h < ns; ++h) {
                        for (uint64_t k = 0; k < states; ++k) {
                            fill(rng, data0);
                            fill(rng, stack0);
                            van_cpu_state s0;
                            van_cpu_state_init(&s0);
                            for (int r = 0; r < 31; ++r) {
                                const uint64_t c = rng.below(10);
                                s0.x[r] = c < 5 ? kDataVa + (rng.below(kDataSize - 1024) & ~7ull)
                                          : c < 7 ? kStackVa + (rng.below(kStackSize - 1024) & ~7ull)
                                          : c < 9 ? rng.below(64) : rng.next();
                            }
                            s0.sp = kStackVa + kStackSize / 2 - 16 * rng.below(64);
                            s0.pc = kCodeVa + 4ull * hints[h];
                            s0.pstate = uint64_t(rng.below(16)) << 28;
                            s0.tpidr_el0 = kDataVa + 0x100 * rng.below(64);
                            for (auto& v : s0.v) {
                                v[0] = rng.next();
                                v[1] = rng.next();
                            }
                            const bool covered = van_codegen_word_state(u, hints[h]) == 2;
                            for (int cold = 0; cold < 2; ++cold) {
                                Outcome a = run(ref, s0, data0, stack0, cold);
                                // the page it faulted on mapped, again (the mapping only grows within a hot
                                // page, so nothing either engine holds goes stale)
                                while (a.kind == VAN_EXIT_PAGE_FAULT &&
                                       map_faulted(set, pg, root, a.ex, lazy_base, rng)) {
                                    ++lazy_pages;
                                    a = run(ref, s0, data0, stack0, cold);
                                }
                                if (a.kind == VAN_EXIT_BUDGET) {
                                    ++T.budget;
                                    continue;
                                }
                                const Outcome b = run(ue, s0, data0, stack0, cold);
                                ++T.runs;
                                T.len[len_bucket(a.charged)]++;
                                if (a.kind == VAN_EXIT_PAGE_FAULT && a.ex.access == VAN_ACCESS_EXEC) ++T.leave;
                                else if (a.kind == VAN_EXIT_PAGE_FAULT) ++T.dfault;
                                else if (a.kind == VAN_EXIT_SYSCALL) ++T.svc;
                                else ++T.other;
                                const std::string why = compare(a, b);
                                if (!why.empty()) {
                                    ++T.mismatches;
                                    if (T.mismatches <= 20 || verbose)
                                        std::fprintf(stderr, "MISMATCH %s+0x%" PRIx64 " word %u map %u cold %d: %s\n",
                                                     name.c_str(), pg.offset, hints[h], map, cold, why.c_str());
                                }
                                if (covered) {
                                    ++T.covered_starts;
                                    if (b.enters == 0) {
                                        ++T.not_entered;
                                        if (T.not_entered <= 20 || verbose)
                                            std::fprintf(stderr, "NOT ENTERED %s+0x%" PRIx64 " word %u map %u cold %d\n",
                                                         name.c_str(), pg.offset, hints[h], map, cold);
                                    }
                                }
                            }
                        }
                    }
                    van_stats after{};
                    van_cpu_get_stats(ue.cpu, &after);
                    T.enters += after.rgn_enters - before.rgn_enters;
                    T.exits += after.rgn_exits - before.rgn_exits;
                    T.steps += after.rgn_steps - before.rgn_steps;
                    T.polls += after.rgn_polls - before.rgn_polls;
                    T.fills += after.rgn_fills - before.rgn_fills;
                }
            }
            van_jit_arena_destroy(arena);
            van_codegen_free(u);
        }
        if (verbose && done % 100 == 0)
            std::fprintf(stderr, "progress: %" PRIu64 " pages, %" PRIu64 " mismatches\n", done,
                         mt[0].mismatches + mt[1].mismatches);
    }
    const char* names[2] = {"T2", "T1"};
    for (int m = 0; m < 2; ++m) {
        const MapTotals& T = mt[m];
        if (!T.units) continue;
        std::printf("TOTAL %s units=%" PRIu64 " reached=%" PRIu64 " covered=%" PRIu64 " code_bytes=%" PRIu64
                    " hot=%" PRIu64 " cold=%" PRIu64 " merged=%" PRIu64 " w_pages=%.0f w_cov=%.0f w_host=%.0f"
                    " runs=%" PRIu64 " budget=%" PRIu64 " mismatches=%" PRIu64 " enters=%" PRIu64 " exits=%" PRIu64
                    " steps=%" PRIu64 " polls=%" PRIu64 " fills=%" PRIu64 " classes=",
                    names[m], T.units, T.reached, T.covered, T.code_bytes, T.hot, T.cold, T.merged, w_pages, T.w_cov,
                    T.w_host, T.runs, T.budget, T.mismatches, T.enters, T.exits, T.steps, T.polls, T.fills);
        for (int c = 0; c < VAN_CODEGEN_CLASSES; ++c) std::printf("%s%" PRIu64, c ? "," : "", T.by_class[c]);
        std::printf("\n");
        std::printf("RUNS %s covered_starts=%" PRIu64 " not_entered=%" PRIu64 " leave=%" PRIu64 " data_fault=%" PRIu64
                    " svc=%" PRIu64 " other=%" PRIu64 " charged<=1,4,16,64,256,1024,4096,more=",
                    names[m], T.covered_starts, T.not_entered, T.leave, T.dfault, T.svc, T.other);
        for (int b = 0; b < 8; ++b) std::printf("%s%" PRIu64, b ? "," : "", T.len[b]);
        std::printf("\n");
    }
    std::printf("TOTAL pages=%" PRIu64 " pages_bad=%" PRIu64 " blocks_bad=%" PRIu64 " gen_failed=%" PRIu64
                " reg_failed=%" PRIu64 " pcrel_pages=%" PRIu64 " faulted_pages=%" PRIu64 " w_total=%.0f w_all=%.0f\n",
                npages, pages_bad, words_bad, gen_failed, reg_failed, extra_pages, lazy_pages, set.weight_files,
                set.weight_all);
    std::vector<std::pair<double, std::string>> unc;
    for (auto& x : uncovered) unc.push_back({x.second, x.first});
    std::sort(unc.rbegin(), unc.rend());
    for (size_t k = 0; k < unc.size() && k < 60; ++k) std::printf("UNCOVERED %s %.0f\n", unc[k].second.c_str(), unc[k].first);
    // a map whose units ran from covered words and never entered one ran no unit code at all
    uint64_t bad = mt[0].mismatches + mt[1].mismatches + gen_failed + reg_failed + mt[0].not_entered +
                   mt[1].not_entered;
    for (const MapTotals& T : mt)
        if (T.units && T.runs && T.enters == 0) {
            std::fprintf(stderr, "no unit code ran\n");
            ++bad;
        }
    return bad ? 1 : 0;
}
