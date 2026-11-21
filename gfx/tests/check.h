// SPDX-License-Identifier: GPL-2.0-or-later
//
// Minimal test harness of the gfx tests: TEST(name) registers a case,
// CHECK records a failure and continues, REQUIRE ends the case.
#pragma once

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace gfx_test {

struct Case {
    const char* name;
    void (*fn)();
};

inline std::vector<Case>& cases()
{
    static std::vector<Case> c;
    return c;
}

inline int& failures()
{
    static int n = 0;
    return n;
}

struct Register {
    Register(const char* name, void (*fn)()) { cases().push_back(Case{name, fn}); }
};

struct Abort {};

inline void fail(const char* file, int line, const char* what)
{
    std::fprintf(stderr, "%s:%d: FAILED: %s\n", file, line, what);
    failures()++;
}

// Runs every case (or the one named by argv[1]); 0 if all passed.
inline int run_all(int argc, char** argv)
{
    int ran = 0;
    for (const Case& c : cases()) {
        if (argc > 1 && std::strcmp(argv[1], c.name) != 0) continue;
        const int before = failures();
        try {
            c.fn();
        } catch (const Abort&) {
        }
        ran++;
        std::printf("%s %s\n", failures() == before ? "PASS" : "FAIL", c.name);
    }
    if (!ran) {
        std::fprintf(stderr, "no test case matched\n");
        return 1;
    }
    std::printf("%d cases, %d failures\n", ran, failures());
    return failures() ? 1 : 0;
}

}  // namespace gfx_test

#define GFX_TEST_CAT2(a, b) a##b
#define GFX_TEST_CAT(a, b) GFX_TEST_CAT2(a, b)
#define TEST(name)                                                              \
    static void name();                                                         \
    static gfx_test::Register GFX_TEST_CAT(register_, name)(#name, &name);      \
    static void name()
#define CHECK(cond)                                                             \
    do {                                                                        \
        if (!(cond)) gfx_test::fail(__FILE__, __LINE__, #cond);                 \
    } while (0)
#define REQUIRE(cond)                                                           \
    do {                                                                        \
        if (!(cond)) {                                                          \
            gfx_test::fail(__FILE__, __LINE__, #cond);                          \
            throw gfx_test::Abort{};                                            \
        }                                                                       \
    } while (0)
