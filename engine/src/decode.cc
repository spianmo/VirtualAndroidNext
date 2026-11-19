// SPDX-License-Identifier: GPL-2.0-or-later
//
// Table-driven decoder: the generated kForms table, bucketed by bits 31:21;
// the first matching row wins.
#include <vector>

#include "internal.h"

namespace van {

const void* const kGadgetAddr[G_COUNT] = {
#define VAN_G(n) reinterpret_cast<const void*>(&van_g_##n),
#include "gadget_list.inc"
#undef VAN_G
};

namespace {

constexpr size_t kForms_n = sizeof(kForms) / sizeof(kForms[0]);
static_assert(kForms_n == F_COUNT);

constexpr uint32_t kBucketShift = 21;
constexpr uint32_t kBuckets = 1u << (32 - kBucketShift);

struct Buckets {
    std::vector<std::vector<uint16_t>> rows = std::vector<std::vector<uint16_t>>(kBuckets);
    Buckets() {
        for (uint32_t g = 0; g < kBuckets; ++g) {
            const uint32_t gbits = g << kBucketShift;
            for (uint16_t i = 0; i < kForms_n; ++i) {
                const uint32_t m = kForms[i].mask & ~((1u << kBucketShift) - 1);
                if ((kForms[i].value & m) == (gbits & m)) rows[g].push_back(i);
            }
        }
    }
};

const Buckets& buckets() {
    static const Buckets b;
    return b;
}

}  // namespace

const FormDesc* decode(uint32_t insn) {
    for (uint16_t i : buckets().rows[insn >> kBucketShift]) {
        if ((insn & kForms[i].mask) == kForms[i].value) return &kForms[i];
    }
    return nullptr;
}

static inline uint64_t ones(unsigned n) { return n >= 64 ? ~0ull : (1ull << n) - 1; }

static inline uint64_t ror_bits(uint64_t v, unsigned r, unsigned esize) {
    r %= esize;
    if (r == 0) return v;
    return ((v >> r) | (v << (esize - r))) & ones(esize);
}

static inline uint64_t replicate(uint64_t elem, unsigned esize, unsigned datasize) {
    uint64_t out = 0;
    for (unsigned i = 0; i < datasize; i += esize) out |= elem << i;
    return out;
}

bool decode_bit_masks(uint32_t n, uint32_t imms, uint32_t immr, bool immediate,
                      unsigned datasize, uint64_t* wmask, uint64_t* tmask) {
    const uint32_t combined = (n << 6) | (~imms & 0x3f);
    int len = -1;
    for (int i = 6; i >= 0; --i) {
        if (combined & (1u << i)) {
            len = i;
            break;
        }
    }
    if (len < 1) return false;
    const unsigned esize = 1u << len;
    if (esize > datasize) return false;
    const uint32_t levels = esize - 1;
    if (immediate && (imms & levels) == levels) return false;
    const uint32_t s = imms & levels;
    const uint32_t r = immr & levels;
    const uint32_t d = (s - r) & levels;
    const uint64_t welem = ones(s + 1);
    const uint64_t telem = ones(d + 1);
    *wmask = replicate(ror_bits(welem, r, esize), esize, datasize);
    *tmask = replicate(telem, esize, datasize);
    return true;
}

}  // namespace van
