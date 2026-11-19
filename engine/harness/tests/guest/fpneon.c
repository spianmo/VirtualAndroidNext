/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: floating point and NEON. Built at -O2 and -O3 (where GCC
   and Clang vectorize the loops); results are printed exactly (%a) and as
   digests of their bits. libm's sin/cos/exp/log/pow/atan2 are included. */
#include <inttypes.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "digest.h"

#define N 4096
#define M 48

static float fa[N], fb[N], fc[N];
static double da[N], db[N], dc[N];
static int16_t sa[N], sb[N], sc[N];
static int8_t ba[N], bb[N];
static int32_t ia[N], ib[N];
static uint8_t ua[N], ub[N];
static float ma[M][M], mb[M][M], mc[M][M];

static uint64_t fbits(float f) {
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}
static uint64_t dbits(double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}
static double unit(void) { return (double)(rnd() >> 11) * (1.0 / 9007199254740992.0); }

int main(void) {
    uint64_t h = DIGEST_INIT;
    for (int i = 0; i < N; ++i) {
        fa[i] = (float)(unit() * 200.0 - 100.0);
        fb[i] = (float)(unit() * 2.0 - 1.0);
        da[i] = unit() * 1e6 - 5e5;
        db[i] = unit() - 0.5;
        sa[i] = (int16_t)rnd();
        sb[i] = (int16_t)rnd();
        ba[i] = (int8_t)rnd();
        bb[i] = (int8_t)rnd();
        ia[i] = (int32_t)rnd();
        ib[i] = (int32_t)(rnd() % 1000) + 1;
        ua[i] = (uint8_t)rnd();
        ub[i] = (uint8_t)rnd();
    }
    for (int i = 0; i < M; ++i)
        for (int j = 0; j < M; ++j) {
            ma[i][j] = (float)(unit() - 0.5);
            mb[i][j] = (float)(unit() - 0.5);
        }

    /* saxpy, daxpy, products, divides, square roots */
    for (int i = 0; i < N; ++i) fc[i] = 2.5f * fa[i] + fb[i];
    for (int i = 0; i < N; ++i) dc[i] = 0.75 * da[i] - db[i] * da[i];
    for (int i = 0; i < N; ++i) fc[i] += fa[i] / (fb[i] + 3.0f);
    for (int i = 0; i < N; ++i) dc[i] += sqrt(fabs(da[i]));
    for (int i = 0; i < N; ++i) fc[i] = fmaf(fa[i], fb[i], fc[i]);
    for (int i = 0; i < N; ++i) fc[i] = fminf(fc[i], 50.0f) + fmaxf(fb[i], -0.25f);
    for (int i = 0; i < N; ++i) h = mix(h, fbits(fc[i]));
    for (int i = 0; i < N; ++i) h = mix(h, dbits(dc[i]));

    /* reductions (in source order without -ffast-math) */
    float fs = 0;
    double ds = 0;
    for (int i = 0; i < N; ++i) fs += fa[i] * fb[i];
    for (int i = 0; i < N; ++i) ds += da[i] * db[i];
    printf("dot %a %a\n", (double)fs, ds);

    /* integer vectors: widening, saturating-free arithmetic, min/max, shifts */
    for (int i = 0; i < N; ++i) sc[i] = (int16_t)(sa[i] * sb[i] + (sa[i] >> 3));
    for (int i = 0; i < N; ++i) h = mix(h, (uint16_t)sc[i]);
    int32_t acc = 0;
    for (int i = 0; i < N; ++i) acc += ba[i] * bb[i];
    h = mix(h, (uint32_t)acc);
    for (int i = 0; i < N; ++i) ia[i] = ia[i] / ib[i] + (ia[i] > 0 ? ia[i] % 7 : -(ia[i] % 5));
    for (int i = 0; i < N; ++i) h = mix(h, (uint32_t)ia[i]);
    unsigned sad = 0;
    for (int i = 0; i < N; ++i) sad += (unsigned)abs(ua[i] - ub[i]);
    h = mix(h, sad);
    uint8_t mx = 0, mn = 255;
    for (int i = 0; i < N; ++i) {
        mx = ua[i] > mx ? ua[i] : mx;
        mn = ub[i] < mn ? ub[i] : mn;
    }
    h = mix(h, (uint64_t)mx << 8 | mn);

    /* conversions */
    for (int i = 0; i < N; ++i) {
        h = mix(h, (uint64_t)(int64_t)da[i]);
        h = mix(h, (uint32_t)(int32_t)fa[i]);
        h = mix(h, fbits((float)ia[i]));
        h = mix(h, dbits((double)(int64_t)rnd()));
        h = mix(h, fbits((float)da[i]));
        h = mix(h, (uint64_t)lrint(dc[i]));
        h = mix(h, fbits(roundf(fa[i])) ^ fbits(floorf(fb[i] * 10)) ^ fbits(truncf(fa[i] * 3)));
    }

    /* matrix multiply */
    for (int i = 0; i < M; ++i)
        for (int j = 0; j < M; ++j) {
            float s = 0;
            for (int k = 0; k < M; ++k) s += ma[i][k] * mb[k][j];
            mc[i][j] = s;
        }
    for (int i = 0; i < M; ++i)
        for (int j = 0; j < M; ++j) h = mix(h, fbits(mc[i][j]));

    /* libm */
    double lm = 0;
    for (int i = 0; i < 2000; ++i) {
        const double x = (i - 1000) * 0.0137;
        lm += sin(x) + cos(x * 0.5) + exp(x * 0.01) + log(fabs(x) + 1.0) + atan2(x, 1.5) + pow(fabs(x), 0.3);
        h = mix(h, dbits(tanh(x)) ^ dbits(cbrt(x)));
        h = mix(h, fbits(sinf((float)x)) ^ fbits(expf((float)x * 0.1f)));
    }
    printf("libm %a\n", lm);

    /* special values */
    volatile double z = 0.0, one = 1.0, big = 1e308;
    printf("special %a %a %a %a %d\n", one / z, -one / z, big * 10, sqrt(-one) == sqrt(-one) ? 1.0 : 0.0,
           isnan(z / z));
    printf("fpneon %016" PRIx64 "\n", h);
    return 0;
}
