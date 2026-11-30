// SPDX-License-Identifier: GPL-2.0-or-later
//
// Units for the pages of a hot set, against the gadgets (abi.md §22): every
// page that holds a block of the set's hottest share (entries x words; 99.9 %
// by default) is read from the guest root, its words checked against the
// blocks' content hashes, and generated with both register maps from all of
// the set's block starts in it. The unit is registered with an engine of its
// own; from the page's block starts (the hottest first, at most --starts),
// with register states drawn per run (pointers into a data window and a
// stack, small and random values), the page runs on that engine and on one
// without units, warm and with the TLBs dropped first. Other pages are not
// mapped, so a run ends where it leaves the page (an instruction abort), at a
// fault, an exception or the budget. Every run must end with the same exit
// and state; runs ending at the budget on the gadgets are counted, not
// compared. Reports coverage, code size and host instructions per guest
// instruction, weighted by the hot set's counts, per map.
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

#include "internal.h"
#include "van/codegen.h"
#include "van/engine.h"

namespace {

constexpr uint64_t kCodeVa = 0x10000000;
constexpr uint64_t kDataVa = 0x20000000, kDataSize = 64 * 1024;
constexpr uint64_t kStackVa = 0x30000000, kStackSize = 32 * 1024;
constexpr uint64_t kBudget = 20000;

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

struct Block {
    uint64_t count, hash, file, offset;
    uint32_t nwords;
};

struct PageKey {
    uint64_t file, off;
    bool operator<(const PageKey& o) const { return file != o.file ? file < o.file : off < o.off; }
};

struct PageInfo {
    std::vector<size_t> blocks;  // indexes into the block list
    double weight = 0;
    bool selected = false;
};

// ---- the address space of one page: the same VAs and host memory for both engines ----
alignas(4096) uint8_t g_code[4096];
std::vector<uint8_t> g_data(kDataSize), g_stack(kStackSize);

int provider(void*, uint64_t va, uint32_t, van_page* out) {
    if (va == kCodeVa) {
        out->host = g_code;
        out->prot = VAN_PROT_READ | VAN_PROT_EXEC;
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
    std::vector<uint8_t> data, stack;
};

Outcome run(Eng& g, const van_cpu_state& init, const std::vector<uint8_t>& d0, const std::vector<uint8_t>& s0,
            bool cold) {
    Outcome o;
    o.st = init;
    g_data = d0;
    g_stack = s0;
    if (cold) van_cpu_flush_tlb(g.cpu);
    o.kind = van_run(g.cpu, &o.st, kBudget, &o.ex);
    o.data = g_data;
    o.stack = g_stack;
    return o;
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
    return {};
}

struct MapTotals {
    uint64_t units = 0, reached = 0, covered = 0, code_bytes = 0, hot = 0, cold = 0, merged = 0;
    double w_cov = 0, w_host = 0;
    uint64_t runs = 0, mismatches = 0, budget = 0, enters = 0, exits = 0, steps = 0, polls = 0, fills = 0;
    uint64_t by_class[VAN_CODEGEN_CLASSES] = {};
};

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
    FILE* f = std::fopen(hotset, "r");
    if (!f) {
        std::fprintf(stderr, "cannot read %s\n", hotset);
        return 1;
    }
    std::unordered_map<uint64_t, std::string> files;
    std::vector<Block> blocks;
    static char buf[1 << 20];
    uint64_t anon = 0;
    double total_all = 0;
    while (std::fgets(buf, sizeof buf, f)) {
        std::string line = buf;
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        if (line.rfind("file ", 0) == 0) {
            files[std::strtoull(line.c_str() + 5, nullptr, 16)] = line.substr(22);
        } else if (line.rfind("block ", 0) == 0) {
            char* p = nullptr;
            Block b{};
            b.count = std::strtoull(line.c_str() + 6, &p, 10);
            b.hash = std::strtoull(p, &p, 16);
            b.file = std::strtoull(p, &p, 16);
            while (*p == ' ') ++p;
            if (*p == '-') {  // anonymous code: no page to read; its words count in the total
                ++anon;
                p += 1;
                while (*p == ' ') ++p;
                size_t n = 1;
                for (const char* q = p; *q; ++q) n += *q == ',';
                total_all += double(b.count) * double(n);
                continue;
            }
            b.offset = std::strtoull(p, &p, 16);
            while (*p == ' ') ++p;
            if (*p != '@') continue;
            b.nwords = uint32_t(std::strtoul(p + 1, nullptr, 10));
            blocks.push_back(b);
            total_all += double(b.count) * b.nwords;
        }
    }
    std::fclose(f);
    // the pages of the hottest blocks (file-backed)
    std::vector<size_t> order(blocks.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return double(blocks[a].count) * blocks[a].nwords > double(blocks[b].count) * blocks[b].nwords;
    });
    double total = 0;
    for (const Block& b : blocks) total += double(b.count) * b.nwords;
    std::map<PageKey, PageInfo> pages;
    for (size_t i = 0; i < blocks.size(); ++i) {
        if ((blocks[i].offset & 0xfff) / 4 + blocks[i].nwords > 1024) continue;  // not one page
        PageInfo& pi = pages[{blocks[i].file, blocks[i].offset & ~0xfffull}];
        pi.blocks.push_back(i);
        pi.weight += double(blocks[i].count) * blocks[i].nwords;
    }
    double acc = 0;
    for (size_t i : order) {
        if (acc >= min_share * total) break;
        acc += double(blocks[i].count) * blocks[i].nwords;
        auto it = pages.find({blocks[i].file, blocks[i].offset & ~0xfffull});
        if (it != pages.end()) it->second.selected = true;
    }
    std::vector<std::pair<PageKey, PageInfo*>> sel;
    double w_sel = 0;
    for (auto& p : pages)
        if (p.second.selected) {
            sel.push_back({p.first, &p.second});
            w_sel += p.second.weight;
        }
    std::sort(sel.begin(), sel.end(), [](const auto& a, const auto& b) { return a.second->weight > b.second->weight; });
    std::printf("hotset: %zu file-backed blocks, %" PRIu64 " anonymous; %zu pages; %zu pages hold %.1f%% of the "
                "file-backed weight (%.1f%% with the rest of their pages; file-backed = %.1f%% of all)\n",
                blocks.size(), anon, pages.size(), sel.size(), 100.0 * min_share, 100.0 * w_sel / total,
                100.0 * total / total_all);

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
    uint64_t done = 0;
    for (size_t pi = 0; pi < sel.size() && done < max_pages; ++pi) {
        if (pi % shards != shard) continue;
        ++done;
        const PageKey& key = sel[pi].first;
        const PageInfo& info = *sel[pi].second;
        auto fit = files.find(key.file);
        if (fit == files.end()) {
            ++pages_bad;
            continue;
        }
        const std::string path = std::string(root) + fit->second;
        static const bool trace = std::getenv("VAN_HOTSET_TRACE") != nullptr;
        if (trace) std::fprintf(stderr, "page %s+0x%" PRIx64 "\n", fit->second.c_str(), key.off);
        const int fd = open(path.c_str(), O_RDONLY);
        std::memset(g_code, 0, sizeof g_code);
        const ssize_t got = fd >= 0 ? pread(fd, g_code, 4096, off_t(key.off)) : -1;
        if (fd >= 0) close(fd);
        if (got <= 0) {
            ++pages_bad;
            continue;
        }
        van_engine_invalidate_code(ref.e, g_code, sizeof g_code);
        van_aspace_invalidate_all(ref.as);
        // hints: the block starts whose words match, hottest first
        const uint32_t* words = reinterpret_cast<const uint32_t*>(g_code);
        std::vector<std::pair<uint64_t, uint16_t>> starts;
        for (size_t bi : info.blocks) {
            const Block& b = blocks[bi];
            const uint32_t w0 = uint32_t((b.offset & 0xfff) / 4);
            if (van_code_hash(words + w0, b.nwords) != b.hash) {
                ++words_bad;
                continue;
            }
            starts.push_back({b.count, uint16_t(w0)});
        }
        if (starts.empty()) {
            ++pages_bad;
            continue;
        }
        std::sort(starts.rbegin(), starts.rend());
        std::vector<uint16_t> hints;
        for (const auto& s : starts) hints.push_back(s.second);
        ++npages;
        w_pages += info.weight;
        for (size_t mi = 0; mi < map_list.size(); ++mi) {
            const uint32_t map = map_list[mi];
            MapTotals& T = mt[map == VAN_UNIT_MAP_PINNED ? 0 : 1];
            int err = 0;
            van_codegen_unit* u = van_codegen_generate(g_code, hints.data(), hints.size(), map, VAN_CODEGEN_F_LINT, &err);
            if (!u) {
                if (err != VAN_CODEGEN_E_EMPTY) {
                    std::fprintf(stderr, "GENERATION FAILED %s+0x%" PRIx64 " map %u: %d\n", fit->second.c_str(),
                                 key.off, map, err);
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
            for (size_t bi : info.blocks) {
                const Block& b = blocks[bi];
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
            van_jit_arena* arena = van_jit_arena_create(van_codegen_code_size(u) + 4096);
            void* at = arena ? van_jit_arena_place(arena, van_codegen_code(u), van_codegen_code_size(u)) : nullptr;
            if (!at || van_jit_arena_seal(arena) != 0) {
                ++reg_failed;
                van_jit_arena_destroy(arena);
                van_codegen_free(u);
                continue;
            }
            van_unit d;
            van_codegen_describe(u, at, &d);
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
                            for (auto& b : data0) b = uint8_t(rng.next());
                            for (auto& b : stack0) b = uint8_t(rng.next());
                            van_cpu_state s0;
                            van_cpu_state_init(&s0);
                            for (int r = 0; r < 31; ++r) {
                                const uint64_t c = rng.below(10);
                                s0.x[r] = c < 4 ? kDataVa + (rng.below(kDataSize - 1024) & ~7ull)
                                          : c < 6 ? kStackVa + (rng.below(kStackSize - 1024) & ~7ull)
                                          : c < 8 ? rng.below(64) : rng.next();
                            }
                            s0.sp = kStackVa + kStackSize / 2 - 16 * rng.below(64);
                            s0.pc = kCodeVa + 4ull * hints[h];
                            s0.pstate = uint64_t(rng.below(16)) << 28;
                            s0.tpidr_el0 = kDataVa + 0x100 * rng.below(64);
                            for (auto& v : s0.v) {
                                v[0] = rng.next();
                                v[1] = rng.next();
                            }
                            for (int cold = 0; cold < 2; ++cold) {
                                const Outcome a = run(ref, s0, data0, stack0, cold);
                                if (a.kind == VAN_EXIT_BUDGET) {
                                    ++T.budget;
                                    continue;
                                }
                                const Outcome b = run(ue, s0, data0, stack0, cold);
                                ++T.runs;
                                const std::string why = compare(a, b);
                                if (!why.empty()) {
                                    ++T.mismatches;
                                    if (T.mismatches <= 20 || verbose)
                                        std::fprintf(stderr, "MISMATCH %s+0x%" PRIx64 " word %u map %u cold %d: %s\n",
                                                     fit->second.c_str(), key.off, hints[h], map, cold, why.c_str());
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
    }
    std::printf("TOTAL pages=%" PRIu64 " pages_bad=%" PRIu64 " blocks_bad=%" PRIu64 " gen_failed=%" PRIu64
                " reg_failed=%" PRIu64 " w_total=%.0f w_all=%.0f\n",
                npages, pages_bad, words_bad, gen_failed, reg_failed, total, total_all);
    std::vector<std::pair<double, std::string>> unc;
    for (auto& x : uncovered) unc.push_back({x.second, x.first});
    std::sort(unc.rbegin(), unc.rend());
    for (size_t k = 0; k < unc.size() && k < 60; ++k) std::printf("UNCOVERED %s %.0f\n", unc[k].second.c_str(), unc[k].first);
    const uint64_t bad = mt[0].mismatches + mt[1].mismatches + gen_failed + reg_failed;
    return bad ? 1 : 0;
}
