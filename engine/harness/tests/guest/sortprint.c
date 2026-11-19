/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: qsort, bsearch, printf/snprintf of every conversion,
   strtod/strtol round trips, setjmp/longjmp and varargs. */
#include <inttypes.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "digest.h"

#define N 100000

static int cmp_int(const void* a, const void* b) {
    const int x = *(const int*)a, y = *(const int*)b;
    return (x > y) - (x < y);
}
static int cmp_str(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

static int vsum(int n, ...) {
    va_list ap;
    va_start(ap, n);
    int s = 0;
    for (int i = 0; i < n; ++i) s += i & 1 ? (int)va_arg(ap, double) : va_arg(ap, int);
    va_end(ap);
    return s;
}

static jmp_buf jb;
static int deep(int n) {
    if (n < 0) return 0;
    if (n == 0) longjmp(jb, 42);
    return deep(n - 1) + 1;
}

int main(void) {
    static int v[N];
    for (int i = 0; i < N; ++i) v[i] = (int)(rnd() % 1000000) - 500000;
    qsort(v, N, sizeof v[0], cmp_int);
    uint64_t h = DIGEST_INIT;
    for (int i = 0; i < N; ++i) h = mix(h, (uint32_t)v[i]);
    int key = v[N / 3];
    const int* f = bsearch(&key, v, N, sizeof v[0], cmp_int);
    printf("sorted %016" PRIx64 " min %d max %d found %d\n", h, v[0], v[N - 1], f && *f == key);

    static char words[5000][12];
    static char* wp[5000];
    for (int i = 0; i < 5000; ++i) {
        const int len = 1 + (int)(rnd() % 10);
        for (int k = 0; k < len; ++k) words[i][k] = (char)('a' + rnd() % 26);
        words[i][len] = 0;
        wp[i] = words[i];
    }
    qsort(wp, 5000, sizeof wp[0], cmp_str);
    printf("words %s %s %s\n", wp[0], wp[2500], wp[4999]);

    char buf[256];
    uint64_t hp = DIGEST_INIT;
    for (int i = 0; i < 20000; ++i) {
        const double d = (double)(int64_t)rnd() / (double)(rnd() | 1) * ((i & 3) ? 1.0 : 1e-300);
        const int n = snprintf(buf, sizeof buf, "%d|%x|%o|%lld|%.3e|%g|%.17g|%a|%10.4f|%-8s|%c|%%", (int)rnd(),
                               (unsigned)rnd(), (unsigned)(rnd() & 0xffff), (long long)rnd(), d, d, d, d, d / 1e10,
                               i & 1 ? "odd" : "even", 'A' + i % 26);
        for (int k = 0; k < n; ++k) hp = mix(hp, (unsigned char)buf[k]);
        char* end = NULL;
        snprintf(buf, sizeof buf, "%.17g", d);
        const double back = strtod(buf, &end);
        if (back != d && d == d) printf("strtod mismatch %s\n", buf);
        hp = mix(hp, (uint64_t)strtoll(buf, NULL, 10));
    }
    printf("printf %016" PRIx64 "\n", hp);
    printf("%s|%5.2f|%e|%08.3f|%+d|%#x|%#o|%.0f|%.0f\n", "fmt", 3.14159, 6.02214076e23, -2.5, 7, 255, 8, 0.5,
           1.5);
    printf("vsum %d\n", vsum(6, 1, 2.9, 3, 4.1, 5, 6.5));
    const int j = setjmp(jb);
    if (j == 0) deep(100);
    printf("longjmp %d\n", j);
    printf("strtol %ld %lu %lld\n", strtol("-0x7fff", NULL, 0), strtoul("0777", NULL, 0),
           strtoll("123456789012345", NULL, 10));
    return 0;
}
