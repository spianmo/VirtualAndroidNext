// SPDX-License-Identifier: GPL-2.0-or-later
//
// Writes the code of generated units for codegen-llvm (check_units.py): pages
// of every lowering class (engine-native-diff's sequences are not needed; the
// pages are random words of the integer, load/store, branch, system and
// FP/SIMD spaces plus a fixed page of every class's forms), both maps, every
// word a hint. Output: one binary file of all units' words.
//
//   codegen_unit_dump OUT [--pages N] [--seed S]
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "internal.h"
#include "van/codegen.h"

namespace {

uint64_t g_x = 0x2545f4914f6cdd1dull;
uint64_t next() {
    g_x ^= g_x << 13;
    g_x ^= g_x >> 7;
    g_x ^= g_x << 17;
    return g_x;
}

// A random implemented word, biased to the spaces the generator lowers.
uint32_t word() {
    for (;;) {
        uint32_t w = uint32_t(next() >> 11);
        switch (next() % 6) {
        case 0: w = (w & ~0x1c000000u) | 0x10000000u; break;  // data processing, immediate
        case 1: w = (w & ~0x0e000000u) | 0x0a000000u; break;  // data processing, register
        case 2: w = (w & ~0x0a000000u) | 0x08000000u; break;  // loads and stores
        case 3: w = (w & ~0x1c000000u) | 0x14000000u; break;  // branches, system
        case 4: w = (w & ~0x0e000000u) | 0x0e000000u; break;  // FP/SIMD
        default: break;
        }
        const van::FormDesc* f = van::decode(w);
        if (f && f->status == van::FormStatus::Impl) return w;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s OUT [--pages N] [--seed S]\n", argv[0]);
        return 2;
    }
    unsigned pages = 64;
    for (int i = 2; i + 1 < argc; i += 2) {
        if (!std::strcmp(argv[i], "--pages")) pages = unsigned(std::strtoul(argv[i + 1], nullptr, 0));
        else if (!std::strcmp(argv[i], "--seed")) g_x ^= std::strtoull(argv[i + 1], nullptr, 0) * 0x9e3779b97f4a7c15ull;
    }
    FILE* out = std::fopen(argv[1], "wb");
    if (!out) return 1;
    std::vector<uint16_t> hints(1024);
    for (uint16_t i = 0; i < 1024; ++i) hints[i] = i;
    uint64_t units = 0, words = 0, covered = 0;
    for (unsigned p = 0; p < pages; ++p) {
        uint32_t page[1024];
        for (uint32_t& w : page) w = word();
        for (uint32_t map : {VAN_UNIT_MAP_PINNED, VAN_UNIT_MAP_STATE}) {
            for (uint32_t flags : {0u, uint32_t(VAN_CODEGEN_F_NO_MERGE)}) {
                int err = 0;
                van_codegen_unit* u =
                    van_codegen_generate(page, hints.data(), hints.size(), map, flags | VAN_CODEGEN_F_LINT, &err);
                if (!u) {
                    if (err == VAN_CODEGEN_E_EMPTY) continue;
                    std::fprintf(stderr, "generation failed: %d\n", err);
                    return 1;
                }
                const size_t n = van_codegen_code_size(u);
                if (std::fwrite(van_codegen_code(u), 1, n, out) != n) return 1;
                ++units;
                words += n / 4;
                covered += van_codegen_unit_stats(u)->covered;
                van_codegen_free(u);
            }
        }
    }
    std::fclose(out);
    std::printf("units %llu words %llu covered guest words %llu\n", (unsigned long long)units,
                (unsigned long long)words, (unsigned long long)covered);
    return 0;
}
