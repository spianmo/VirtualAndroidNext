/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: libc string and memory routines (glibc picks its ifunc
   variants from AT_HWCAP and MIDR) over every small size and alignment,
   checked against byte loops and digested. */
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "digest.h"

#define BUF 4096

static unsigned char src[BUF + 64], dst[BUF + 64], ref[BUF + 64];

/* Only the sign of a comparison is specified; ifunc variants differ in magnitude. */
static uint64_t sgn(int r) { return (uint64_t)((r > 0) - (r < 0) + 1); }

static int fail(const char* what, size_t n, size_t a, size_t b) {
    printf("FAIL %s n=%zu a=%zu b=%zu\n", what, n, a, b);
    return 1;
}

int main(void) {
    uint64_t h = DIGEST_INIT;
    int bad = 0;
    for (size_t i = 0; i < sizeof src; ++i) src[i] = (unsigned char)(rnd() % 251 + 1);
    for (size_t n = 0; n < 300; ++n) {
        for (size_t a = 0; a < 16; ++a) {
            for (size_t b = 0; b < 16; b += 3) {
                memset(dst, 0xee, sizeof dst);
                memcpy(dst + b, src + a, n);
                for (size_t k = 0; k < sizeof dst; ++k) ref[k] = 0xee;
                for (size_t k = 0; k < n; ++k) ref[b + k] = src[a + k];
                if (memcmp(dst, ref, sizeof dst) != 0) bad |= fail("memcpy", n, a, b);
                memmove(dst + a, dst + b, n);
                memmove(ref + a, ref + b, n);
                if (memcmp(dst, ref, sizeof dst) != 0) bad |= fail("memmove", n, a, b);
                memset(dst + a, (int)(n & 0xff), n);
                for (size_t k = 0; k < n; ++k) ref[a + k] = (unsigned char)n;
                if (memcmp(dst, ref, sizeof dst) != 0) bad |= fail("memset", n, a, b);
                h = mix(h, sgn(memcmp(src + a, src + b, n)));
            }
        }
    }
    /* Large copies, overlapping both ways. */
    for (size_t n = 1000; n < BUF; n = n * 3 / 2) {
        memcpy(dst, src, BUF);
        memmove(dst + 17, dst, n);
        memmove(dst, dst + 33, n);
        for (size_t k = 0; k < BUF; k += 61) h = mix(h, dst[k]);
    }
    /* Strings. */
    char s[600], t[600];
    for (int round = 0; round < 2000; ++round) {
        const size_t len = (size_t)(rnd() % 500), off = (size_t)(rnd() % 16);
        for (size_t k = 0; k < len; ++k) s[off + k] = (char)('a' + rnd() % 26);
        s[off + len] = 0;
        size_t ref_len = 0;
        while (s[off + ref_len]) ++ref_len;
        if (strlen(s + off) != ref_len) bad |= fail("strlen", len, off, 0);
        strcpy(t + (round & 15), s + off);
        if (strcmp(t + (round & 15), s + off) != 0) bad |= fail("strcpy", len, off, 0);
        h = mix(h, strlen(s + off));
        const char* c = strchr(s + off, 'q');
        h = mix(h, c ? (uint64_t)(c - (s + off)) : 999);
        const char* r = strrchr(s + off, 'z');
        h = mix(h, r ? (uint64_t)(r - (s + off)) : 999);
        const char* ss = strstr(s + off, "ab");
        h = mix(h, ss ? (uint64_t)(ss - (s + off)) : 999);
        h = mix(h, sgn(strncmp(s + off, t + (round & 15), len / 2)));
        h = mix(h, sgn(strcmp(s + off, t)));
        const void* m = memchr(s + off, 'm', len);
        h = mix(h, m ? (uint64_t)((const char*)m - (s + off)) : 999);
        h = mix(h, strspn(s + off, "abcdef"));
        h = mix(h, strcspn(s + off, "xyz"));
        h = mix(h, strnlen(s + off, 100));
    }
    char* d = strdup("van-user strings");
    h = mix(h, strlen(d));
    free(d);
    printf("strings %016" PRIx64 " %s\n", h, bad ? "MISMATCH" : "ok");
    return bad;
}
