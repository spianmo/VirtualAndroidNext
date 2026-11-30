// SPDX-License-Identifier: GPL-2.0-or-later
//
// Checks shared by codegen-unit's sources (failures counted in g_failures).
#pragma once

#include <cinttypes>
#include <cstdint>
#include <cstdio>

extern int g_failures;

#define CHECK(c)                                                                \
    do {                                                                        \
        if (!(c)) {                                                             \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

#define CHECK_EQ(a, b)                                                          \
    do {                                                                        \
        const uint64_t va_ = uint64_t(a), vb_ = uint64_t(b);                    \
        if (va_ != vb_) {                                                       \
            std::fprintf(stderr, "%s:%d: %s = %" PRIx64 ", expected %" PRIx64 "\n", __FILE__, __LINE__, #a, va_, vb_); \
            ++g_failures;                                                       \
        }                                                                       \
    } while (0)

void run_encoder_tests();
void run_lowering_tests();
