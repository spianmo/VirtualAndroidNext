/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Guest program: the GCC/Clang __atomic builtins of every width and memory
   order. Built three ways: LL/SC (-march=armv8-a -mno-outline-atomics),
   LSE (-march=armv8.1-a) and outline atomics (the libgcc helpers choose LSE
   from AT_HWCAP at run time). 128-bit operations go through libatomic. */
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>

#include "digest.h"

#define OPS(T, v, h)                                                                     \
    do {                                                                                 \
        const T x = (T)rnd(), y = (T)rnd();                                              \
        h = mix(h, (uint64_t)__atomic_fetch_add(&v, x, __ATOMIC_RELAXED));              \
        h = mix(h, (uint64_t)__atomic_fetch_sub(&v, y, __ATOMIC_ACQUIRE));              \
        h = mix(h, (uint64_t)__atomic_fetch_and(&v, x | y, __ATOMIC_RELEASE));          \
        h = mix(h, (uint64_t)__atomic_fetch_or(&v, x & 0x0f0f, __ATOMIC_ACQ_REL));      \
        h = mix(h, (uint64_t)__atomic_fetch_xor(&v, y, __ATOMIC_SEQ_CST));              \
        h = mix(h, (uint64_t)__atomic_fetch_nand(&v, x, __ATOMIC_SEQ_CST));             \
        h = mix(h, (uint64_t)__atomic_add_fetch(&v, 3, __ATOMIC_SEQ_CST));              \
        h = mix(h, (uint64_t)__atomic_exchange_n(&v, x, __ATOMIC_ACQ_REL));             \
        T e = (T)(x + (rnd() & 1));                                                      \
        h = mix(h, (uint64_t)__atomic_compare_exchange_n(&v, &e, y, 0, __ATOMIC_SEQ_CST, \
                                                        __ATOMIC_RELAXED));              \
        h = mix(h, (uint64_t)e);                                                         \
        e = __atomic_load_n(&v, __ATOMIC_ACQUIRE);                                       \
        while (!__atomic_compare_exchange_n(&v, &e, (T)(e * 3 + 1), 1, __ATOMIC_ACQ_REL, \
                                            __ATOMIC_ACQUIRE)) {                         \
        }                                                                                \
        __atomic_store_n(&v, (T)(__atomic_load_n(&v, __ATOMIC_SEQ_CST) ^ x),            \
                         __ATOMIC_RELEASE);                                              \
        h = mix(h, (uint64_t)__atomic_load_n(&v, __ATOMIC_RELAXED));                     \
    } while (0)

static uint8_t v8;
static uint16_t v16;
static uint32_t v32;
static uint64_t v64;
static unsigned __int128 v128;
static atomic_flag flag = ATOMIC_FLAG_INIT;

int main(void) {
    uint64_t h = DIGEST_INIT;
    for (int i = 0; i < 20000; ++i) {
        OPS(uint8_t, v8, h);
        OPS(uint16_t, v16, h);
        OPS(uint32_t, v32, h);
        OPS(uint64_t, v64, h);
        const unsigned __int128 x = ((unsigned __int128)rnd() << 64) | rnd();
        unsigned __int128 e = __atomic_load_n(&v128, __ATOMIC_ACQUIRE);
        h = mix(h, (uint64_t)__atomic_compare_exchange_n(&v128, &e, x, 0, __ATOMIC_SEQ_CST,
                                                        __ATOMIC_SEQ_CST));
        __atomic_store_n(&v128, e ^ x, __ATOMIC_RELEASE);
        const unsigned __int128 l = __atomic_exchange_n(&v128, x + 1, __ATOMIC_ACQ_REL);
        h = mix(h, (uint64_t)l ^ (uint64_t)(l >> 64));
        h = mix(h, (uint64_t)atomic_flag_test_and_set(&flag));
        if (i & 1) atomic_flag_clear(&flag);
        atomic_thread_fence(memory_order_seq_cst);
        atomic_signal_fence(memory_order_acq_rel);
    }
    printf("atomics %016" PRIx64 " v8=%u v16=%u v32=%u v64=%016" PRIx64 "\n", h, v8, v16, v32, v64);
    return 0;
}
