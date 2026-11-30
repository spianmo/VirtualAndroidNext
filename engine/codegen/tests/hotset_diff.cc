// SPDX-License-Identifier: GPL-2.0-or-later
//
// Units for the pages of a hot set, against the gadgets (abi.md §22): every
// page that holds a block of the set's hottest 99.9 % (entries x words) is
// read from the guest root, its words checked against the blocks' content
// hashes, and generated with both register maps from all of the set's block
// starts in it. From every block start, with register states drawn per page
// (pointers into a data window and a stack, small and random values), the
// page runs once on gadgets and once with its unit (warm and empty TLBs);
// other pages are not mapped, so a run ends where it leaves the page (an
// instruction abort), at a fault, an exception or the budget. Every run must
// end with the same exit and state; runs ending at the budget are counted.
// Reports coverage, code size and host instructions per guest instruction.
//
//   hotset_diff --hotset FILE --root DIR [--map pinned|state|both] [--states K]
//               [--shard I --shards N] [--max-pages N] [--min-share F]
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
#include "standin.h"
#include "van/codegen.h"
#include "van/engine.h"

namespace {

constexpr uint64_t kCodeVa = 0x10000000;
constexpr uint64_t kDataVa = 0x20000000, kDataSize = 256 * 1024;
constexpr uint64_t kStackVa = 0x30000000, kStackSize = 64 * 1024;
constexpr uint64_t kBudget = 200000;
constexpr uint64_t kMixedLimit = 400000;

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

// ---- the address space of one page ----
std::vector<uint8_t> g_code(4096), g_data(kDataSize), g_stack(kStackSize);

int provider(void*, uint64_t va, uint32_t, van_page* out) {
    if (va == kCodeVa) {
        out->host = g_code.data();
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

struct Outcome {
    van_cpu_state st;
    van_exit ex{};
    uint32_t kind = 0;
    bool finished = true;
    std::vector<uint8_t> data, stack;
};

bool page_has_exclusive(uint64_t pc) {
    if (pc < kCodeVa || pc - kCodeVa >= 4096) return false;
    for (uint64_t p = pc; p < kCodeVa + 4096; p += 4) {
        uint32_t w;
        std::memcpy(&w, g_code.data() + (p - kCodeVa), 4);
        const van::FormDesc* f = van::decode(w);
        if (f && (!std::strcmp(f->cls, "atomic") || !std::strcmp(f->name, "CLREX"))) return true;
    }
    return false;
}

Outcome reference(van_cpu* cpu, const van_cpu_state& init) {
    Outcome o;
    o.st = init;
    o.kind = van_run(cpu, &o.st, kBudget, &o.ex);
    o.finished = o.kind != VAN_EXIT_BUDGET;
    o.data = g_data;
    o.stack = g_stack;
    return o;
}

Outcome mixed(van_cpu* cpu, standin::Runtime& rt, const van_cpu_state& init, bool cold) {
    Outcome o;
    o.st = init;
    int64_t budget = int64_t(1) << 40;
    uint64_t charged = 0;
    for (uint64_t n = 0; n < kMixedLimit; ++n) {
        if (rt.covered(o.st.pc)) {
            if (cold) rt.flush_tlb();
            const int64_t before = budget;
            const standin::Result r = rt.run(&o.st, o.st.pc, &budget);
            charged += uint64_t(before - budget);
            if (charged > 4 * kBudget) break;
            const bool step = r.mode == VAN_UNIT_EXIT_STEP || r.tail == standin::Tail::kStep ||
                              r.tail == standin::Tail::kInsn;
            if (!step) continue;
        }
        van::Monitor m = *van::monitor(&o.st);
        const bool excl = page_has_exclusive(o.st.pc);
        o.kind = van_run(cpu, &o.st, 1, &o.ex);
        charged += 8;
        if (o.kind != VAN_EXIT_BUDGET) {
            o.data = g_data;
            o.stack = g_stack;
            return o;
        }
        if (!excl) *van::monitor(&o.st) = m;
        if (charged > 4 * kBudget) break;
    }
    o.finished = false;
    return o;
}

std::string compare(const Outcome& a, const Outcome& b) {
    char buf[256];
    if (a.kind != b.kind || a.ex.pc != b.ex.pc) {
        std::snprintf(buf, sizeof buf, "exit: gadgets %u at %" PRIx64 ", units %u at %" PRIx64, a.kind, a.ex.pc, b.kind,
                      b.ex.pc);
        return buf;
    }
    if (a.ex.fault_addr != b.ex.fault_addr || a.ex.esr != b.ex.esr || a.ex.access != b.ex.access ||
        a.ex.insn != b.ex.insn)
        return "exit record differs";
    for (int i = 0; i < 31; ++i)
        if (a.st.x[i] != b.st.x[i]) {
            std::snprintf(buf, sizeof buf, "x%d: gadgets %016" PRIx64 " units %016" PRIx64, i, a.st.x[i], b.st.x[i]);
            return buf;
        }
    if (a.st.sp != b.st.sp) return "sp differs";
    if ((a.st.pstate & 0xf0000000u) != (b.st.pstate & 0xf0000000u)) return "nzcv differs";
    if (std::memcmp(a.st.v, b.st.v, sizeof a.st.v)) return "V registers differ";
    if (a.st.fpcr != b.st.fpcr || a.st.fpsr != b.st.fpsr) return "fpcr/fpsr differ";
    if (a.st.tpidr_el0 != b.st.tpidr_el0) return "tpidr differs";
    if (a.data != b.data) return "data window differs";
    if (a.stack != b.stack) return "stack differs";
    return {};
}

struct Totals {
    uint64_t pages = 0, pages_bad = 0, units[2] = {}, covered[2] = {}, reached[2] = {}, code_bytes[2] = {};
    uint64_t hot[2] = {}, cold[2] = {};
    double w_all = 0, w_cov[2] = {}, w_host[2] = {}, w_guest[2] = {};
    uint64_t runs = 0, mismatches = 0, unfinished = 0, entries = 0;
    std::map<std::string, double> uncovered;  // form -> weight
};

}  // namespace

int main(int argc, char** argv) {
    const char* hotset = nullptr;
    const char* root = nullptr;
    const char* maps = "both";
    uint64_t states = 2, shard = 0, shards = 1, max_pages = UINT64_MAX;
    double min_share = 0.999;
    bool verbose = false;
    for (int i = 1; i < argc; ++i) {
        auto arg = [&](const char* n) { return !std::strcmp(argv[i], n) && i + 1 < argc; };
        if (arg("--hotset")) hotset = argv[++i];
        else if (arg("--root")) root = argv[++i];
        else if (arg("--map")) maps = argv[++i];
        else if (arg("--states")) states = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--shard")) shard = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--shards")) shards = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--max-pages")) max_pages = std::strtoull(argv[++i], nullptr, 0);
        else if (arg("--min-share")) min_share = std::strtod(argv[++i], nullptr);
        else if (!std::strcmp(argv[i], "--verbose")) verbose = true;
        else {
            std::fprintf(stderr, "usage: %s --hotset FILE --root DIR [--map pinned|state|both] [--states K] "
                                 "[--shard I --shards N] [--max-pages N] [--min-share F] [--verbose]\n", argv[0]);
            return 2;
        }
    }
    if (!hotset || !root || !shards || shard >= shards) {
        std::fprintf(stderr, "hotset_diff: --hotset and --root are required\n");
        return 2;
    }
    // ---- the hot set ----
    FILE* f = std::fopen(hotset, "r");
    if (!f) {
        std::fprintf(stderr, "cannot read %s\n", hotset);
        return 1;
    }
    std::unordered_map<uint64_t, std::string> files;
    std::vector<Block> blocks;
    std::string line;
    char buf[1 << 16];
    uint64_t anon = 0;
    while (std::fgets(buf, sizeof buf, f)) {
        line = buf;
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
            if (*p == '-') {
                ++anon;
                continue;  // anonymous code: no page to read
            }
            b.offset = std::strtoull(p, &p, 16);
            while (*p == ' ') ++p;
            if (*p != '@') continue;
            b.nwords = uint32_t(std::strtoul(p + 1, nullptr, 10));
            blocks.push_back(b);
        }
    }
    std::fclose(f);
    // the pages of the hottest blocks
    std::vector<size_t> order(blocks.size());
    for (size_t i = 0; i < order.size(); ++i) order[i] = i;
    std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return blocks[a].count * blocks[a].nwords > blocks[b].count * blocks[b].nwords;
    });
    double total = 0;
    for (const Block& b : blocks) total += double(b.count) * b.nwords;
    std::map<PageKey, PageInfo> pages;
    for (size_t i = 0; i < blocks.size(); ++i) {
        PageInfo& pi = pages[{blocks[i].file, blocks[i].offset & ~0xfffull}];
        pi.blocks.push_back(i);
        pi.weight += double(blocks[i].count) * blocks[i].nwords;
    }
    double acc = 0;
    for (size_t i : order) {
        if (acc >= min_share * total) break;
        acc += double(blocks[i].count) * blocks[i].nwords;
        pages[{blocks[i].file, blocks[i].offset & ~0xfffull}].selected = true;
    }
    std::vector<std::pair<PageKey, PageInfo*>> sel;
    for (auto& p : pages)
        if (p.second.selected) sel.push_back({p.first, &p.second});
    std::sort(sel.begin(), sel.end(), [](const auto& a, const auto& b) { return a.second->weight > b.second->weight; });
    std::printf("hotset: %zu file-backed blocks (%" PRIu64 " anonymous skipped), %zu pages, %zu pages hold %.1f%%\n",
                blocks.size(), anon, pages.size(), sel.size(), 100.0 * min_share);

    // ---- the engine ----
    van_engine* e = van_engine_create(nullptr);
    const van_mmu_ops ops{&provider};
    van_aspace* as = van_aspace_create(e, &ops, nullptr);
    van_cpu* cpu = van_cpu_create(e);
    van_cpu_set_aspace(cpu, as);
    std::vector<uint32_t> map_list;
    if (!std::strcmp(maps, "pinned") || !std::strcmp(maps, "both")) map_list.push_back(VAN_UNIT_MAP_PINNED);
    if (!std::strcmp(maps, "state") || !std::strcmp(maps, "both")) map_list.push_back(VAN_UNIT_MAP_STATE);

    Totals t;
    Rng rng{0x9e3779b97f4a7c15ull ^ shard};
    std::vector<uint8_t> data0(kDataSize), stack0(kStackSize);
    for (size_t k = 0; k < kDataSize; ++k) data0[k] = uint8_t(rng.next());
    for (size_t k = 0; k < kStackSize; ++k) stack0[k] = uint8_t(rng.next());
    uint64_t done = 0;
    for (size_t pi = 0; pi < sel.size() && done < max_pages; ++pi) {
        if (pi % shards != shard) continue;
        ++done;
        const PageKey& key = sel[pi].first;
        const PageInfo& info = *sel[pi].second;
        auto fit = files.find(key.file);
        if (fit == files.end()) {
            ++t.pages_bad;
            continue;
        }
        const std::string path = std::string(root) + fit->second;
        const int fd = open(path.c_str(), O_RDONLY);
        std::fill(g_code.begin(), g_code.end(), 0);
        ssize_t got = fd >= 0 ? pread(fd, g_code.data(), 4096, off_t(key.off)) : -1;
        if (fd >= 0) close(fd);
        if (got <= 0) {
            ++t.pages_bad;
            continue;
        }
        // hints: block starts whose words match
        std::vector<uint16_t> hints;
        const uint32_t* words = reinterpret_cast<const uint32_t*>(g_code.data());
        bool bad = false;
        for (size_t bi : info.blocks) {
            const Block& b = blocks[bi];
            const uint32_t w0 = uint32_t((b.offset & 0xfff) / 4);
            if (w0 + b.nwords > 1024 || van_code_hash(words + w0, b.nwords) != b.hash) {
                bad = true;
                continue;
            }
            hints.push_back(uint16_t(w0));
        }
        if (bad) ++t.pages_bad;
        if (hints.empty()) continue;
        ++t.pages;
        van_aspace_invalidate_all(as);
        t.w_all += info.weight;
        for (size_t mi = 0; mi < map_list.size(); ++mi) {
            const uint32_t map = map_list[mi];
            int err = 0;
            van_codegen_unit* u = van_codegen_generate(g_code.data(), hints.data(), hints.size(), map,
                                                       VAN_CODEGEN_F_LINT, &err);
            if (!u) {
                if (err != VAN_CODEGEN_E_EMPTY) {
                    std::fprintf(stderr, "GENERATION FAILED %s+0x%" PRIx64 " map %u: %d\n", fit->second.c_str(),
                                 key.off, map, err);
                    ++t.mismatches;
                }
                continue;
            }
            const van_codegen_stats* s = van_codegen_unit_stats(u);
            t.units[mi]++;
            t.covered[mi] += s->covered;
            t.reached[mi] += s->reached;
            t.code_bytes[mi] += van_codegen_code_size(u);
            t.hot[mi] += s->hot_words;
            t.cold[mi] += s->cold_words;
            for (size_t bi : info.blocks) {
                const Block& b = blocks[bi];
                const uint32_t w0 = uint32_t((b.offset & 0xfff) / 4);
                if (w0 + b.nwords > 1024) continue;
                for (uint32_t k = 0; k < b.nwords; ++k) {
                    const double wt = double(b.count);
                    if (van_codegen_word_state(u, w0 + k) == 2) {
                        t.w_cov[mi] += wt;
                        t.w_host[mi] += wt * van_codegen_word_size(u, w0 + k);
                        t.w_guest[mi] += wt;
                    } else if (mi == 0) {
                        const van::FormDesc* fd2 = van::decode(words[w0 + k]);
                        t.uncovered[fd2 ? fd2->name : "unallocated"] += wt;
                    }
                }
            }
            standin::Runtime rt(map, &ops, nullptr, 4 << 20);
            rt.add(kCodeVa, u);
            for (uint16_t h : hints) {
                for (uint64_t k = 0; k < states; ++k) {
                    van_cpu_state s0;
                    van_cpu_state_init(&s0);
                    for (int r = 0; r < 31; ++r) {
                        const uint64_t c = rng.below(10);
                        s0.x[r] = c < 4 ? kDataVa + (rng.below(kDataSize - 4096) & ~7ull)
                                  : c < 6 ? kStackVa + (rng.below(kStackSize - 4096) & ~7ull)
                                  : c < 8 ? rng.below(64) : rng.next();
                    }
                    s0.sp = kStackVa + kStackSize / 2 - 16 * rng.below(64);
                    s0.pc = kCodeVa + 4ull * h;
                    s0.pstate = uint64_t(rng.below(16)) << 28;
                    s0.tpidr_el0 = kDataVa + 0x1000;
                    for (auto& v : s0.v) {
                        v[0] = rng.next();
                        v[1] = rng.next();
                    }
                    for (int variant = 0; variant < 2; ++variant) {
                        std::memcpy(g_data.data(), data0.data(), kDataSize);
                        std::memcpy(g_stack.data(), stack0.data(), kStackSize);
                        const Outcome ref = reference(cpu, s0);
                        std::memcpy(g_data.data(), data0.data(), kDataSize);
                        std::memcpy(g_stack.data(), stack0.data(), kStackSize);
                        const Outcome mix = mixed(cpu, rt, s0, variant == 1);
                        ++t.runs;
                        if (!ref.finished || !mix.finished) {
                            ++t.unfinished;
                            continue;
                        }
                        const std::string why = compare(ref, mix);
                        if (!why.empty()) {
                            ++t.mismatches;
                            if (t.mismatches <= 20 || verbose)
                                std::fprintf(stderr, "MISMATCH %s+0x%" PRIx64 " word %u map %u variant %d: %s\n",
                                             fit->second.c_str(), key.off, h, map, variant, why.c_str());
                        }
                    }
                }
            }
            t.entries += rt.enters;
        }
    }
    van_engine_destroy(e);
    const char* names[2] = {"T2", "T1"};
    for (size_t mi = 0; mi < map_list.size(); ++mi) {
        const size_t n = map_list[mi] == VAN_UNIT_MAP_PINNED ? 0 : 1;
        std::printf("TOTAL %s units=%" PRIu64 " reached=%" PRIu64 " covered=%" PRIu64 " code_bytes=%" PRIu64
                    " hot=%" PRIu64 " cold=%" PRIu64 " w_all=%.0f w_cov=%.0f w_host=%.0f w_guest=%.0f\n",
                    names[n], t.units[mi], t.reached[mi], t.covered[mi], t.code_bytes[mi], t.hot[mi], t.cold[mi],
                    t.w_all, t.w_cov[mi], t.w_host[mi], t.w_guest[mi]);
    }
    std::printf("TOTAL runs pages=%" PRIu64 " pages_bad=%" PRIu64 " runs=%" PRIu64 " unfinished=%" PRIu64
                " entries=%" PRIu64 " mismatches=%" PRIu64 "\n",
                t.pages, t.pages_bad, t.runs, t.unfinished, t.entries, t.mismatches);
    std::vector<std::pair<double, std::string>> unc;
    for (auto& u : t.uncovered) unc.push_back({u.second, u.first});
    std::sort(unc.rbegin(), unc.rend());
    for (size_t k = 0; k < unc.size() && k < 40; ++k) std::printf("UNCOVERED %s %.0f\n", unc[k].second.c_str(), unc[k].first);
    return t.mismatches ? 1 : 0;
}
