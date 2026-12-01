// SPDX-License-Identifier: GPL-2.0-or-later
//
// Test-only: what an AAPCS64 callee may do to the host's FP/SIMD registers.
// The test providers and the stand-in's helpers call it, so a unit that keeps
// guest V registers in host V registers across a helper call (RH_FILL,
// RH_SPW: the engine's translation reaches the embedder's provider) without
// loading them again reads these values: v0-v7 and v16-v31 whole, the upper
// halves of v8-v15 (only their low 64 bits are callee-saved).
#pragma once

#include <cstdint>

namespace van_test {

inline void clobber_host_v() {
#if defined(__aarch64__)
    const uint64_t junk = 0xa5a5a5a5a5a5a5a5ull;
    __asm__ volatile(
        "movi v0.16b, #0xa5\n\tmovi v1.16b, #0xa5\n\tmovi v2.16b, #0xa5\n\tmovi v3.16b, #0xa5\n\t"
        "movi v4.16b, #0xa5\n\tmovi v5.16b, #0xa5\n\tmovi v6.16b, #0xa5\n\tmovi v7.16b, #0xa5\n\t"
        "movi v16.16b, #0xa5\n\tmovi v17.16b, #0xa5\n\tmovi v18.16b, #0xa5\n\tmovi v19.16b, #0xa5\n\t"
        "movi v20.16b, #0xa5\n\tmovi v21.16b, #0xa5\n\tmovi v22.16b, #0xa5\n\tmovi v23.16b, #0xa5\n\t"
        "movi v24.16b, #0xa5\n\tmovi v25.16b, #0xa5\n\tmovi v26.16b, #0xa5\n\tmovi v27.16b, #0xa5\n\t"
        "movi v28.16b, #0xa5\n\tmovi v29.16b, #0xa5\n\tmovi v30.16b, #0xa5\n\tmovi v31.16b, #0xa5\n\t"
        "mov v8.d[1], %0\n\tmov v9.d[1], %0\n\tmov v10.d[1], %0\n\tmov v11.d[1], %0\n\t"
        "mov v12.d[1], %0\n\tmov v13.d[1], %0\n\tmov v14.d[1], %0\n\tmov v15.d[1], %0"
        :
        : "r"(junk)
        : "v0", "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13", "v14", "v15",
          "v16", "v17", "v18", "v19", "v20", "v21", "v22", "v23", "v24", "v25", "v26", "v27", "v28", "v29", "v30",
          "v31");
#endif
}

}  // namespace van_test
