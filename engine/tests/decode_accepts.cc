// SPDX-License-Identifier: GPL-2.0-or-later
//
// Tooling helper for engine-llvm-profile: reads little-endian instruction
// words from a file and writes one byte per word, 1 when the translator
// executes it (an implemented form whose emitter accepts the encoding) and 0
// when it exits Undefined.
//
//   engine_decode_accepts <words.bin> <verdicts.bin>
#include <cstdio>
#include <cstring>
#include <vector>

#include "internal.h"

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: %s <words.bin> <verdicts.bin>\n", argv[0]);
        return 2;
    }
    FILE* in = std::fopen(argv[1], "rb");
    if (!in) {
        std::perror(argv[1]);
        return 1;
    }
    std::vector<uint32_t> words;
    uint32_t w;
    while (std::fread(&w, 4, 1, in) == 1) words.push_back(w);
    std::fclose(in);
    static uint8_t page[VAN_GUEST_PAGE_SIZE];
    std::vector<uint8_t> out(words.size());
    for (size_t i = 0; i < words.size(); ++i) {
        const van::FormDesc* f = van::decode(words[i]);
        if (!f || f->status != van::FormStatus::Impl) continue;
        std::memcpy(page, &words[i], 4);
        van::Tx t;
        t.page = page;
        t.max_insns = 1;
        t.slot_start.push_back(0);
        t.form = f;
        out[i] = f->emit(t, words[i]) ? 1 : 0;
    }
    FILE* o = std::fopen(argv[2], "wb");
    if (!o || std::fwrite(out.data(), 1, out.size(), o) != out.size()) {
        std::perror(argv[2]);
        return 1;
    }
    std::fclose(o);
    return 0;
}
