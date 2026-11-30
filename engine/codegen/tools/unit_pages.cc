// SPDX-License-Identifier: GPL-2.0-or-later
//
// van_unit_pages: writes the page set of a hot set (engine/codegen/README.md,
// "Page sets"): the pages holding the hottest share of its executed words,
// read from a guest root (the image's files), each with its block starts as
// hints. The Mac units tier (runtime engine_units) generates units from it.
// The output holds image bytes: keep it out of the repository.
//
//   van_unit_pages --hotset FILE --root DIR --out FILE [--share F]
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "hotset_pages.h"
#include "van/codegen.h"
#include "van/engine.h"

int main(int argc, char** argv) {
    const char* hotset = nullptr;
    const char* root = nullptr;
    const char* out = nullptr;
    double share = 0.999;
    for (int i = 1; i < argc; ++i) {
        auto arg = [&](const char* n) { return !std::strcmp(argv[i], n) && i + 1 < argc; };
        if (arg("--hotset")) hotset = argv[++i];
        else if (arg("--root")) root = argv[++i];
        else if (arg("--out")) out = argv[++i];
        else if (arg("--share")) share = std::strtod(argv[++i], nullptr);
        else {
            std::fprintf(stderr, "usage: %s --hotset FILE --root DIR --out FILE [--share F]\n", argv[0]);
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
    for (const auto& pg : s.pages) {
        uint8_t page[4096];
        std::vector<uint16_t> starts;
        std::string name;
        if (!van::hotset_pages::load(s, pg, root, page, &starts, &mismatched, &name)) {
            ++unreadable;
            continue;
        }
        if (starts.empty()) continue;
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
        weight += pg.weight;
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
    std::printf("van_unit_pages: %u pages (%.2f%% of the hot set's executed words), %" PRIu64 " unreadable, %" PRIu64
                " blocks whose words differ from the root's\n",
                n, 100.0 * weight / s.weight_all, unreadable, mismatched);
    return 0;
}
