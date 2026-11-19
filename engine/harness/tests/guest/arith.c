/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: integer arithmetic of every width (divides, shifts,
   rotates, bit counts, byte reversal, 128-bit products, overflow checks,
   extensions, conditional selects, bitfields). */
#include <inttypes.h>
#include <stdio.h>

#include "digest.h"

static uint64_t bitrev(uint64_t a) {
    uint64_t r = 0;
    for (int k = 0; k < 64; ++k) r |= ((a >> k) & 1) << (63 - k);
    return r;
}

int main(void) {
    uint64_t h = DIGEST_INIT;
    for (int i = 0; i < 300000; ++i) {
        const uint64_t a = rnd(), b = (i & 7) ? rnd() : rnd() >> (rnd() & 63);
        const int64_t sa = (int64_t)a, sb = (int64_t)b;
        const uint32_t a32 = (uint32_t)a, b32 = (uint32_t)b;
        const int32_t sa32 = (int32_t)a32, sb32 = (int32_t)b32;
        const unsigned sh = b & 63, sh32 = b & 31;
        h = mix(h, a + b);
        h = mix(h, a - b);
        h = mix(h, a * b);
        h = mix(h, b ? a / b : 0);
        h = mix(h, b ? a % b : 0);
        h = mix(h, (sb && !(sa == INT64_MIN && sb == -1)) ? (uint64_t)(sa / sb) : 0);
        h = mix(h, (sb && !(sa == INT64_MIN && sb == -1)) ? (uint64_t)(sa % sb) : 0);
        h = mix(h, a32 * b32);
        h = mix(h, b32 ? a32 / b32 : 0);
        h = mix(h, (sb32 && !(sa32 == INT32_MIN && sb32 == -1)) ? (uint32_t)(sa32 / sb32) : 0);
        h = mix(h, a << sh);
        h = mix(h, a >> sh);
        h = mix(h, (uint64_t)(sa >> sh));
        h = mix(h, a32 << sh32);
        h = mix(h, (uint64_t)(int64_t)(sa32 >> sh32));
        h = mix(h, (a << sh) | (a >> ((64 - sh) & 63)));
        h = mix(h, (uint64_t)__builtin_popcountll(a));
        h = mix(h, a ? (uint64_t)__builtin_clzll(a) : 64);
        h = mix(h, a ? (uint64_t)__builtin_ctzll(a) : 64);
        h = mix(h, (uint64_t)__builtin_clrsbll(sa));
        h = mix(h, __builtin_bswap64(a));
        h = mix(h, __builtin_bswap32(a32));
        h = mix(h, __builtin_bswap16((uint16_t)a));
        const unsigned __int128 p = (unsigned __int128)a * b;
        h = mix(h, (uint64_t)(p >> 64));
        const __int128 sp = (__int128)sa * sb;
        h = mix(h, (uint64_t)(sp >> 64));
        h = mix(h, (uint64_t)((uint64_t)sa32 * (uint64_t)(int64_t)sb32));
        uint64_t o;
        h = mix(h, (uint64_t)__builtin_add_overflow(a, b, &o));
        h = mix(h, o);
        int64_t so;
        h = mix(h, (uint64_t)__builtin_mul_overflow(sa, sb, &so));
        h = mix(h, (uint64_t)so);
        h = mix(h, (uint64_t)(int64_t)(int8_t)a + (uint64_t)(int64_t)(int16_t)b);
        h = mix(h, (uint64_t)(sa < sb));
        h = mix(h, (uint64_t)(a < b));
        h = mix(h, sa32 > sb32 ? a : b);
        h = mix(h, (a & 0xff00ff00ff00ff00ull) | (b & 0x00ff00ff00ff00ffull));
        h = mix(h, (a >> 13) & 0x7ff);
        h = mix(h, (b & ~(0x3ffull << 20)) | ((a & 0x3ff) << 20));
        h = mix(h, bitrev(a));
    }
    printf("arith %016" PRIx64 "\n", h);
    printf("%" PRId64 " %" PRId64 " %" PRIu64 " %d\n", INT64_MIN / 3, INT64_MIN % 7, UINT64_MAX / 10,
           INT32_MIN / 7);
    return 0;
}
