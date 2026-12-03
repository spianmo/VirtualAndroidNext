// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test helper: a unit's hot and cold parts placed apart in an arena, as the
// units tier and a pack place them (van_codegen_place), with a gap beyond
// the reach of B.cond, CBZ and TBZ between them (so a branch between the
// parts that is not a relocated B or BL leads elsewhere), the cold part
// first when cold_first (a negative distance).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "van/codegen.h"

namespace van::cg::test {

constexpr size_t kSplitGap = size_t(2) << 20;

// Fills *d for registration; false when the arena is full or a branch does not reach.
inline bool place_apart(van_jit_arena* a, van_codegen_unit* u, bool cold_first, van_unit* d) {
    const size_t nh = van_codegen_hot_size(u), nc = van_codegen_code_size(u) - nh;
    void* first = van_jit_arena_reserve(a, cold_first ? nc + 4 : nh);
    void* gap = van_jit_arena_reserve(a, kSplitGap);
    void* second = van_jit_arena_reserve(a, cold_first ? nh : nc + 4);
    if (!first || !gap || !second) return false;
    void* hot = cold_first ? second : first;
    void* cold = cold_first ? first : second;
    std::vector<uint32_t> hw(nh / 4), cw(nc / 4 + 1);
    if (van_codegen_place(u, hot, cold, hw.data(), cw.data()) != 0 || van_jit_arena_write(a, hot, hw.data(), nh) != 0 ||
        van_jit_arena_write(a, cold, cw.data(), nc) != 0)
        return false;
    van_codegen_describe_split(u, hot, cold, d);
    return true;
}

// Arena bytes for n units placed apart of at most bytes of code each.
inline size_t split_arena_bytes(size_t n, size_t bytes) { return n * (bytes + kSplitGap + 64) + 4096; }

}  // namespace van::cg::test
