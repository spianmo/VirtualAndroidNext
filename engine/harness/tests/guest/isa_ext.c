/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: the optional instructions the CPU profile advertises, from
   ACLE intrinsics and auto-vectorized loops: FP16 arithmetic, SDOT/UDOT,
   SQRDMLAH (RDM), AES, PMULL/PMULL2, SHA1, SHA256, SHA512, SHA3 (EOR3,
   RAX1, XAR, BCAX), FJCVTZS and the LRCPC load-acquire. Built with
   -march=armv8.2-a plus those extensions. */
#include <arm_acle.h>
#include <arm_neon.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "digest.h"

#define N 2048

static int8_t sa[N], sb[N];
static uint8_t ua[N], ub[N];
static float16_t ha[N], hb[N], hc[N];
static uint8_t blob[1 << 16];

static uint64_t h128(uint64_t h, uint8x16_t v) {
    uint64_t w[2];
    memcpy(w, &v, 16);
    return mix(mix(h, w[0]), w[1]);
}

int main(void) {
    uint64_t h = DIGEST_INIT;
    for (int i = 0; i < N; ++i) {
        sa[i] = (int8_t)rnd();
        sb[i] = (int8_t)rnd();
        ua[i] = (uint8_t)rnd();
        ub[i] = (uint8_t)rnd();
        ha[i] = (float16_t)((double)(rnd() % 20000) / 100.0 - 100.0);
        hb[i] = (float16_t)((double)(rnd() % 2000) / 1000.0);
    }
    for (size_t i = 0; i < sizeof blob; ++i) blob[i] = (uint8_t)rnd();

    /* dot products (vectorized to SDOT/UDOT) */
    int32_t sd = 0;
    uint32_t ud = 0;
    for (int i = 0; i < N; ++i) sd += sa[i] * sb[i];
    for (int i = 0; i < N; ++i) ud += (uint32_t)ua[i] * ub[i];
    int32x4_t acc = vdupq_n_s32(0);
    for (int i = 0; i < N; i += 16) acc = vdotq_s32(acc, vld1q_s8(sa + i), vld1q_s8(sb + i));
    printf("dot %d %u %d\n", sd, ud, vaddvq_s32(acc));

    /* FP16 */
    for (int i = 0; i < N; ++i) hc[i] = ha[i] * hb[i] + (float16_t)0.5f;
    for (int i = 0; i < N; ++i) hc[i] = hc[i] / (hb[i] + (float16_t)1.0f);
    float16x8_t hv = vdupq_n_f16((float16_t)0.0f);
    for (int i = 0; i < N; i += 8) hv = vfmaq_f16(hv, vld1q_f16(ha + i), vld1q_f16(hb + i));
    for (int i = 0; i < N; ++i) {
        uint16_t b;
        memcpy(&b, &hc[i], 2);
        h = mix(h, b);
    }
    h = h128(h, vreinterpretq_u8_f16(hv));
    h = mix(h, (uint64_t)vaddvq_u16(vreinterpretq_u16_f16(vsqrtq_f16(vabsq_f16(hv)))));

    /* RDM */
    int16x8_t r = vdupq_n_s16(1000);
    for (int i = 0; i < N; i += 16) {
        int16x8_t x, y;
        memcpy(&x, sa + i, 16);
        memcpy(&y, sb + i, 16);
        r = vqrdmlahq_s16(r, x, y);
        r = vqrdmlshq_s16(r, y, vdupq_n_s16(77));
    }
    h = h128(h, vreinterpretq_u8_s16(r));

    /* AES rounds over the blob */
    uint8x16_t st = vld1q_u8(blob), key = vld1q_u8(blob + 16);
    for (size_t i = 32; i + 16 <= sizeof blob; i += 16) {
        st = vaesmcq_u8(vaeseq_u8(st, key));
        st = veorq_u8(st, vld1q_u8(blob + i));
        if ((i & 255) == 0) st = vaesimcq_u8(vaesdq_u8(st, key));
    }
    h = h128(h, st);

    /* PMULL / PMULL2 (GHASH-style) */
    poly64x2_t ph = vreinterpretq_p64_u8(vld1q_u8(blob + 64));
    for (size_t i = 0; i + 16 <= 4096; i += 16) {
        const poly64x2_t d = vreinterpretq_p64_u8(vld1q_u8(blob + i));
        const poly128_t lo = vmull_p64(vgetq_lane_p64(ph, 0), vgetq_lane_p64(d, 0));
        const poly128_t hi = vmull_high_p64(ph, d);
        ph = vreinterpretq_p64_u8(veorq_u8(vreinterpretq_u8_p128(lo), vreinterpretq_u8_p128(hi)));
    }
    h = h128(h, vreinterpretq_u8_p64(ph));
    const poly16x8_t p8 = vmull_p8(vld1_p8((const poly8_t*)blob), vld1_p8((const poly8_t*)blob + 8));
    h = h128(h, vreinterpretq_u8_p16(p8));

    /* SHA1, SHA256, SHA512 schedule and rounds */
    uint32x4_t abcd = vld1q_u32((const uint32_t*)blob), efgh = vld1q_u32((const uint32_t*)blob + 4);
    uint32_t e = blob[40];
    for (size_t i = 0; i + 64 <= 8192; i += 64) {
        uint32x4_t w0 = vld1q_u32((const uint32_t*)(blob + i)), w1 = vld1q_u32((const uint32_t*)(blob + i + 16));
        uint32x4_t w2 = vld1q_u32((const uint32_t*)(blob + i + 32)), w3 = vld1q_u32((const uint32_t*)(blob + i + 48));
        const uint32x4_t s1 = vsha1su1q_u32(vsha1su0q_u32(w0, w1, w2), w3);
        const uint32x4_t c = vsha1cq_u32(abcd, e, s1), p = vsha1pq_u32(c, e, w1), m = vsha1mq_u32(p, e, w2);
        e = vsha1h_u32(vgetq_lane_u32(m, 0));
        const uint32x4_t s2 = vsha256su1q_u32(vsha256su0q_u32(w0, w1), w2, w3);
        const uint32x4_t t = abcd;
        abcd = vsha256hq_u32(m, efgh, s2);
        efgh = vsha256h2q_u32(efgh, t, s2);
    }
    h = h128(h, vreinterpretq_u8_u32(abcd));
    h = h128(h, vreinterpretq_u8_u32(efgh));
    h = mix(h, e);
    uint64x2_t s512a = vld1q_u64((const uint64_t*)blob), s512b = vld1q_u64((const uint64_t*)blob + 2);
    for (size_t i = 0; i + 64 <= 8192; i += 64) {
        const uint64x2_t w0 = vld1q_u64((const uint64_t*)(blob + i)), w1 = vld1q_u64((const uint64_t*)(blob + i + 16));
        const uint64x2_t w2 = vld1q_u64((const uint64_t*)(blob + i + 32));
        const uint64x2_t sch = vsha512su1q_u64(vsha512su0q_u64(w0, w1), w2, w1);
        const uint64x2_t t = vsha512hq_u64(s512a, s512b, sch);
        s512b = vsha512h2q_u64(t, s512a, w2);
        s512a = t;
    }
    h = h128(h, vreinterpretq_u8_u64(s512a));
    h = h128(h, vreinterpretq_u8_u64(s512b));

    /* SHA3 (a Keccak-like mixing) */
    uint64x2_t k0 = vld1q_u64((const uint64_t*)blob + 8), k1 = vld1q_u64((const uint64_t*)blob + 10);
    for (size_t i = 0; i + 32 <= 16384; i += 32) {
        const uint64x2_t d0 = vld1q_u64((const uint64_t*)(blob + i)), d1 = vld1q_u64((const uint64_t*)(blob + i + 16));
        k0 = veor3q_u64(k0, d0, d1);
        k1 = vrax1q_u64(k1, k0);
        k0 = vxarq_u64(k0, k1, 23);
        k1 = vbcaxq_u64(k1, d0, k0);
    }
    h = h128(h, vreinterpretq_u8_u64(k0));
    h = h128(h, vreinterpretq_u8_u64(k1));

    /* FJCVTZS (JavaScript conversion) */
    for (int i = 0; i < 2000; ++i) {
        double d = (double)(int64_t)rnd() / (double)((rnd() & 0xffff) + 1);
        if (i % 7 == 0) d = d * 1e12;
        h = mix(h, (uint32_t)__jcvt(d));
    }

    /* LRCPC: LDAPR through the acquire-PC builtin */
    static uint64_t shared[64];
    for (int i = 0; i < 64; ++i) __atomic_store_n(&shared[i], rnd(), __ATOMIC_RELEASE);
    for (int i = 0; i < 64; ++i) h = mix(h, __atomic_load_n(&shared[i], __ATOMIC_ACQUIRE));

    printf("isa_ext %016" PRIx64 "\n", h);
    return 0;
}
