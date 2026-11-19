/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: the CRC32/CRC32C instructions (ACLE intrinsics, built
   with +crc) against table-driven software CRCs. */
#include <arm_acle.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "digest.h"

#define LEN (1 << 20)

static uint8_t buf[LEN + 16];

static uint32_t sw_crc(uint32_t poly, uint32_t crc, const uint8_t* p, size_t n) {
    static uint32_t tab[2][256];
    const int t = poly == 0xEDB88320u ? 0 : 1;
    if (!tab[t][1]) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ ((c & 1) ? poly : 0);
            tab[t][i] = c;
        }
    }
    for (size_t i = 0; i < n; ++i) crc = tab[t][(crc ^ p[i]) & 0xff] ^ (crc >> 8);
    return crc;
}

static uint32_t hw_crc(int c, uint32_t crc, const uint8_t* p, size_t n) {
    while (n >= 8) {
        uint64_t v;
        memcpy(&v, p, 8);
        crc = c ? __crc32cd(crc, v) : __crc32d(crc, v);
        p += 8;
        n -= 8;
    }
    if (n >= 4) {
        uint32_t v;
        memcpy(&v, p, 4);
        crc = c ? __crc32cw(crc, v) : __crc32w(crc, v);
        p += 4;
        n -= 4;
    }
    if (n >= 2) {
        uint16_t v;
        memcpy(&v, p, 2);
        crc = c ? __crc32ch(crc, v) : __crc32h(crc, v);
        p += 2;
        n -= 2;
    }
    if (n) crc = c ? __crc32cb(crc, *p) : __crc32b(crc, *p);
    return crc;
}

int main(void) {
    for (size_t i = 0; i < sizeof buf; ++i) buf[i] = (uint8_t)rnd();
    uint64_t h = DIGEST_INIT;
    int bad = 0;
    for (size_t n = 0; n < 200; ++n)
        for (size_t off = 0; off < 8; ++off)
            for (int c = 0; c < 2; ++c) {
                const uint32_t poly = c ? 0x82F63B78u : 0xEDB88320u;
                const uint32_t hw = hw_crc(c, ~0u, buf + off, n), sw = sw_crc(poly, ~0u, buf + off, n);
                if (hw != sw) {
                    printf("FAIL n=%zu off=%zu c=%d %08x %08x\n", n, off, c, hw, sw);
                    bad = 1;
                }
                h = mix(h, hw);
            }
    const uint32_t big = ~hw_crc(0, ~0u, buf, LEN), bigc = ~hw_crc(1, ~0u, buf + 3, LEN);
    printf("crc32 %08x crc32c %08x check %s\n", big, bigc,
           big == ~sw_crc(0xEDB88320u, ~0u, buf, LEN) ? "ok" : "MISMATCH");
    printf("crc %016" PRIx64 " %s\n", h, bad ? "MISMATCH" : "ok");
    return bad;
}
