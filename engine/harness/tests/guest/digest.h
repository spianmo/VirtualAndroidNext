/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Shared helpers of the van-user guest programs: a deterministic generator
 * and a digest. Each program prints digests that must equal those of the
 * same binary run natively.
 */
#ifndef VAN_GUEST_DIGEST_H
#define VAN_GUEST_DIGEST_H

#include <stdint.h>

static uint64_t g_rng = 0x9e3779b97f4a7c15ull;

static inline uint64_t rnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return g_rng;
}

static inline uint64_t mix(uint64_t h, uint64_t v) {
    h ^= v;
    h *= 0x100000001b3ull;
    return h ^ (h >> 29);
}

#define DIGEST_INIT 1469598103934665603ull

#endif
