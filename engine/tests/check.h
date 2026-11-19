// SPDX-License-Identifier: GPL-2.0-or-later
//
// A minimal test registry for the engine's unit tests: TEST(name) defines a
// case, CHECK/CHECK_EQ record failures, and van_test_main runs every case (or
// the ones named on the command line) and returns nonzero on any failure.
#pragma once

#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <vector>

namespace check {

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& registry() {
    static std::vector<Case> r;
    return r;
}
inline int& failures() {
    static int f = 0;
    return f;
}
inline int& checks() {
    static int c = 0;
    return c;
}

struct Register {
    Register(const char* n, void (*f)()) { registry().push_back({n, f}); }
};

inline void fail(const char* file, int line, const char* what) {
    std::fprintf(stderr, "%s:%d: check failed: %s\n", file, line, what);
    ++failures();
}

inline void fail_eq(const char* file, int line, const char* a, const char* b, uint64_t va,
                    uint64_t vb) {
    std::fprintf(stderr, "%s:%d: %s == %s failed: 0x%" PRIx64 " vs 0x%" PRIx64 "\n", file, line,
                 a, b, va, vb);
    ++failures();
}

inline int run_all(int argc, char** argv) {
    int ran = 0;
    for (const Case& c : registry()) {
        bool selected = argc <= 1;
        for (int i = 1; i < argc; ++i) selected |= std::strcmp(argv[i], c.name) == 0;
        if (!selected) continue;
        const int before = failures();
        c.fn();
        ++ran;
        std::printf("%-40s %s\n", c.name, failures() == before ? "ok" : "FAILED");
    }
    std::printf("%d cases, %d checks, %d failures\n", ran, checks(), failures());
    return failures() || ran == 0 ? 1 : 0;
}

}  // namespace check

#define TEST(name)                                                   \
    static void test_##name();                                       \
    static const check::Register reg_##name(#name, &test_##name);    \
    static void test_##name()

#define CHECK(cond)                                                  \
    do {                                                             \
        ++check::checks();                                           \
        if (!(cond)) check::fail(__FILE__, __LINE__, #cond);         \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        ++check::checks();                                                                 \
        const uint64_t va_ = uint64_t(a), vb_ = uint64_t(b);                               \
        if (va_ != vb_) check::fail_eq(__FILE__, __LINE__, #a, #b, va_, vb_);              \
    } while (0)
