// SPDX-License-Identifier: GPL-2.0-or-later
//
// van_unit_pages: writes the page set of a hot set (engine/codegen/README.md,
// "Page sets"): the pages holding the hottest share of its executed words,
// read from a guest root (the image's files), each with its block starts as
// hints. The Mac units tier (runtime engine_units) generates units from it.
// The output holds image bytes: keep it out of the repository.
//
//   van_unit_pages --hotset FILE --root DIR --out FILE [--share F]
//                  [--copies NAME:FIRST:N:STRIDE]... [--no-auto-copies]
//
// Copies: a file may hold code in several copies of which a run uses one, so
// a profile sees only that one. Every page of a file of the set whose words
// equal a set page's words with the immediates of pc-relative forms (B, BL,
// B.cond, CBZ/CBNZ, TBZ/TBNZ, ADR/ADRP, literal loads) cleared, and whose
// bytes differ, is added with that page's hints after the set's own pages
// (--no-auto-copies: not). --copies names copies the rule does not find: a
// file whose name ends in NAME holds N copies of the same code, STRIDE bytes
// apart from FIRST (hex; page multiples); a page of the set inside them
// brings the same page of every other copy, with its hints.
#include <sys/stat.h>

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "hotset_pages.h"
#include "van/codegen.h"
#include "van/engine.h"

namespace {

struct Copies {
    std::string name;
    uint64_t first = 0, n = 0, stride = 0;
};

bool parse_copies(const char* s, Copies* c) {
    const char* a = std::strchr(s, ':');
    if (!a) return false;
    c->name.assign(s, size_t(a - s));
    char* e = nullptr;
    c->first = std::strtoull(a + 1, &e, 16);
    if (*e != ':') return false;
    c->n = std::strtoull(e + 1, &e, 10);
    if (*e != ':') return false;
    c->stride = std::strtoull(e + 1, &e, 16);
    return *e == 0 && !c->name.empty() && c->n >= 2 && c->n <= 64 && c->stride && !(c->stride & 0xfff) &&
           !(c->first & 0xfff);
}

bool ends_with(const std::string& s, const std::string& t) {
    return s.size() >= t.size() && s.compare(s.size() - t.size(), t.size(), t) == 0;
}

// A word with the immediate of a pc-relative form cleared.
uint32_t normalized(uint32_t w) {
    if ((w & 0x7C000000u) == 0x14000000u) return w & 0xFC000000u;  // B, BL
    if ((w & 0xFF000010u) == 0x54000000u) return w & 0xFF00001Fu;  // B.cond
    if ((w & 0x7E000000u) == 0x34000000u) return w & 0xFF00001Fu;  // CBZ, CBNZ
    if ((w & 0x7E000000u) == 0x36000000u) return w & 0xFFF8001Fu;  // TBZ, TBNZ
    if ((w & 0x1F000000u) == 0x10000000u) return w & 0x9F00001Fu;  // ADR, ADRP
    if ((w & 0x3B000000u) == 0x18000000u) return w & 0xFF00001Fu;  // LDR (literal), LDRSW, PRFM, FP
    return w;
}

uint64_t normalized_hash(const uint8_t page[4096]) {
    uint32_t w[1024];
    std::memcpy(w, page, 4096);
    for (uint32_t& x : w) x = normalized(x);
    return van_code_hash(w, 1024);
}

// Whether a page holds code worth a copy: not mostly one repeated word
// (padding, zero fill).
bool varied(const uint8_t page[4096]) {
    uint32_t w[1024];
    std::memcpy(w, page, 4096);
    uint32_t same = 0;
    for (uint32_t i = 1; i < 1024; ++i) same += w[i] == w[i - 1];
    return same < 768;
}

}  // namespace

int main(int argc, char** argv) {
    const char* hotset = nullptr;
    const char* root = nullptr;
    const char* out = nullptr;
    double share = 0.999;
    bool auto_copies = true;
    std::vector<Copies> copies;
    for (int i = 1; i < argc; ++i) {
        auto arg = [&](const char* n) { return !std::strcmp(argv[i], n) && i + 1 < argc; };
        if (arg("--hotset")) hotset = argv[++i];
        else if (arg("--root")) root = argv[++i];
        else if (arg("--out")) out = argv[++i];
        else if (arg("--share")) share = std::strtod(argv[++i], nullptr);
        else if (!std::strcmp(argv[i], "--no-auto-copies")) auto_copies = false;
        else if (arg("--copies")) {
            Copies c;
            if (!parse_copies(argv[++i], &c)) {
                std::fprintf(stderr, "van_unit_pages: bad --copies %s (NAME:FIRST:N:STRIDE)\n", argv[i]);
                return 2;
            }
            copies.push_back(c);
        } else {
            std::fprintf(stderr,
                         "usage: %s --hotset FILE --root DIR --out FILE [--share F] [--copies NAME:FIRST:N:STRIDE]... "
                         "[--no-auto-copies]\n",
                         argv[0]);
            return 2;
        }
    }
    if (!hotset || !root || !out) {
        std::fprintf(stderr, "van_unit_pages: --hotset, --root and --out are required\n");
        return 2;
    }
    van::hotset_pages::Set s;
    if (!van::hotset_pages::read(hotset, share, &s)) {
        std::fprintf(stderr, "cannot read %s\n", hotset);
        return 1;
    }
    std::vector<uint8_t> body;
    uint32_t n = 0;
    uint64_t unreadable = 0, mismatched = 0;
    double weight = 0;
    std::set<std::pair<uint64_t, uint64_t>> have;  // (file, offset) of the pages written
    auto put = [&](const uint8_t page[4096], const std::vector<uint16_t>& starts) {
        const uint64_t index = van_code_hash(reinterpret_cast<const uint32_t*>(page), 1024);
        const uint32_t nh = uint32_t(starts.size());
        uint8_t head[16] = {};
        std::memcpy(head, &index, 8);
        std::memcpy(head + 8, &nh, 4);
        body.insert(body.end(), head, head + 16);
        const size_t hb = (size_t(nh) * 2 + 7) & ~size_t(7);
        const size_t at = body.size();
        body.resize(at + hb, 0);
        std::memcpy(body.data() + at, starts.data(), size_t(nh) * 2);
        body.insert(body.end(), page, page + 4096);
        ++n;
    };
    // the pages of the other copies, after the set's own
    struct Extra {
        uint64_t file, offset;
        std::vector<uint16_t> starts;
        bool found = false;  // by the rule, not --copies
    };
    std::vector<Extra> extra;
    // per file of the set: normalized hash -> the set's pages with it, hints
    std::map<uint64_t, std::multimap<uint64_t, std::pair<uint64_t, std::vector<uint16_t>>>> want;
    for (const auto& pg : s.pages) {
        uint8_t page[4096];
        std::vector<uint16_t> starts;
        std::string name;
        if (!van::hotset_pages::load(s, pg, root, page, &starts, &mismatched, &name)) {
            ++unreadable;
            continue;
        }
        if (starts.empty()) continue;
        put(page, starts);
        have.insert({pg.file, pg.offset});
        weight += pg.weight;
        if (auto_copies && varied(page)) want[pg.file].insert({normalized_hash(page), {van_code_hash(reinterpret_cast<const uint32_t*>(page), 1024), starts}});
        for (const Copies& c : copies) {
            if (!ends_with(name, c.name) || pg.offset < c.first || pg.offset >= c.first + c.n * c.stride) continue;
            const uint64_t in = (pg.offset - c.first) % c.stride;
            for (uint64_t k = 0; k < c.n; ++k) extra.push_back({pg.file, c.first + k * c.stride + in, starts});
        }
    }
    // the copies the rule finds: every page of the file, in file order
    for (const auto& [file, by_hash] : want) {
        auto it = s.files.find(file);
        struct stat st {};
        if (it == s.files.end() || stat((std::string(root) + it->second).c_str(), &st) != 0) continue;
        for (uint64_t off = 0; off < uint64_t(st.st_size); off += 4096) {
            uint8_t page[4096];
            if (have.count({file, off}) || !van::hotset_pages::read_page(s, file, off, root, page)) continue;
            auto [lo, hi] = by_hash.equal_range(normalized_hash(page));
            if (lo == hi) continue;
            const uint64_t index = van_code_hash(reinterpret_cast<const uint32_t*>(page), 1024);
            bool same = false;  // equal bytes share a set page's unit already
            for (auto m = lo; m != hi; ++m) same = same || m->second.first == index;
            if (!same) extra.push_back({file, off, lo->second.second, true});
        }
    }
    uint32_t added = 0, found = 0;
    for (const Extra& x : extra) {
        if (!have.insert({x.file, x.offset}).second) continue;
        uint8_t page[4096];
        if (!van::hotset_pages::read_page(s, x.file, x.offset, root, page)) {
            ++unreadable;
            continue;
        }
        put(page, x.starts);
        ++added;
        found += x.found;
    }
    FILE* f = std::fopen(out, "wb");
    if (!f) {
        std::fprintf(stderr, "cannot create %s\n", out);
        return 1;
    }
    uint8_t head[16] = {};
    std::memcpy(head, VAN_CODEGEN_PAGESET_MAGIC, 8);
    std::memcpy(head + 8, &n, 4);
    const bool ok = std::fwrite(head, 1, 16, f) == 16 && std::fwrite(body.data(), 1, body.size(), f) == body.size();
    if (std::fclose(f) != 0 || !ok) {
        std::fprintf(stderr, "cannot write %s\n", out);
        return 1;
    }
    std::printf("van_unit_pages: %u pages (%.2f%% of the hot set's executed words; %u of them copies, %u found by "
                "their words), %" PRIu64 " unreadable, %" PRIu64 " blocks whose words differ from the root's\n",
                n, 100.0 * weight / s.weight_all, added, found, unreadable, mismatched);
    return 0;
}
