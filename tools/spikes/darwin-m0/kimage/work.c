// SPDX-License-Identifier: GPL-2.0-or-later
//
// Spike M0: a deterministic integer workload with more live values than
// there are free general registers, so a compiler that may allocate the
// platform register uses it inside the loop. Built three times: into the
// image with and without -ffixed-x18 (M0_WORK_NAME selects the symbol), and
// natively by Apple clang as the reference.
#include <stdint.h>

#ifndef M0_WORK_NAME
#error "define M0_WORK_NAME"
#endif

#define ROT(v, r) (((v) << (r)) | ((v) >> (64 - (r))))

uint64_t M0_WORK_NAME(uint64_t iters, uint64_t seed);

uint64_t M0_WORK_NAME(uint64_t iters, uint64_t seed)
{
    uint64_t a0 = seed, a1 = seed ^ 0x9e3779b97f4a7c15ull;
    uint64_t a2 = a1 * 3, a3 = a2 + 7, a4 = a3 ^ 0x5555, a5 = a4 * 5;
    uint64_t a6 = a5 + 11, a7 = a6 ^ 0xaaaa, a8 = a7 * 9, a9 = a8 + 13;
    uint64_t b0 = a9 ^ 0x1234, b1 = b0 * 7, b2 = b1 + 17, b3 = b2 ^ 0x4321;
    uint64_t b4 = b3 * 11, b5 = b4 + 19, b6 = b5 ^ 0x6789, b7 = b6 * 13;
    uint64_t b8 = b7 + 23, b9 = b8 ^ 0x9876, c0 = b9 * 15, c1 = c0 + 29;
    uint64_t c2 = c1 ^ 0x3141, c3 = c2 * 17, c4 = c3 + 31, c5 = c4 ^ 0x2718;
    uint64_t c6 = c5 * 19, c7 = c6 + 37, c8 = c7 ^ 0x1618;
    for (uint64_t i = 0; i < iters; i++) {
        a0 += ROT(c8, 7) ^ i;  a1 ^= a0 + ROT(a9, 3);  a2 += a1 ^ ROT(b0, 11);
        a3 ^= a2 + b1;         a4 += a3 ^ ROT(b2, 5);  a5 ^= a4 + b3;
        a6 += a5 ^ ROT(b4, 9); a7 ^= a6 + b5;          a8 += a7 ^ ROT(b6, 13);
        a9 ^= a8 + b7;         b0 += a9 ^ ROT(b8, 17); b1 ^= b0 + b9;
        b2 += b1 ^ ROT(c0, 19); b3 ^= b2 + c1;         b4 += b3 ^ ROT(c2, 23);
        b5 ^= b4 + c3;         b6 += b5 ^ ROT(c4, 29); b7 ^= b6 + c5;
        b8 += b7 ^ ROT(c6, 31); b9 ^= b8 + c7;         c0 += b9 ^ ROT(c8, 37);
        c1 ^= c0 + a0;         c2 += c1 ^ ROT(a1, 41); c3 ^= c2 + a2;
        c4 += c3 ^ ROT(a3, 43); c5 ^= c4 + a4;         c6 += c5 ^ ROT(a5, 47);
        c7 ^= c6 + a6;         c8 += c7 ^ ROT(a7, 53);
    }
    return a0 ^ a1 ^ a2 ^ a3 ^ a4 ^ a5 ^ a6 ^ a7 ^ a8 ^ a9 ^ b0 ^ b1 ^ b2 ^ b3 ^ b4 ^
           b5 ^ b6 ^ b7 ^ b8 ^ b9 ^ c0 ^ c1 ^ c2 ^ c3 ^ c4 ^ c5 ^ c6 ^ c7 ^ c8;
}
