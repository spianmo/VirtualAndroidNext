// SPDX-License-Identifier: GPL-2.0-or-later
//
// A minimal test harness: TEST(name) registers a case, CHECK* record
// failures, REQUIRE* also end the case, main() runs every case (or the ones
// named on the command line) and returns non-zero on failure.
#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace rt_test {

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

inline void fail(const char* file, int line, const std::string& what)
{
    std::fprintf(stderr, "%s:%d: FAIL: %s\n", file, line, what.c_str());
    failures()++;
}

}  // namespace rt_test

#define RT_CAT2(a, b) a##b
#define RT_CAT(a, b) RT_CAT2(a, b)
#define TEST(name)                                                       \
    static void test_##name();                                           \
    static rt_test::Register RT_CAT(reg_, name)(#name, &test_##name);    \
    static void test_##name()

#define CHECK(cond)                                                      \
    do {                                                                 \
        if (!(cond)) rt_test::fail(__FILE__, __LINE__, #cond);           \
    } while (0)
#define REQUIRE(cond)                                                    \
    do {                                                                 \
        if (!(cond)) {                                                   \
            rt_test::fail(__FILE__, __LINE__, #cond);                    \
            throw rt_test::Abort{};                                      \
        }                                                                \
    } while (0)
#define CHECK_EQ(a, b)                                                   \
    do {                                                                 \
        const auto& va_ = (a);                                           \
        const auto& vb_ = (b);                                           \
        if (!(va_ == vb_)) {                                             \
            rt_test::fail(__FILE__, __LINE__, std::string(#a " == " #b)); \
        }                                                                \
    } while (0)

int main(int argc, char** argv)
{
    int run = 0;
    for (const auto& c : rt_test::cases()) {
        bool selected = argc < 2;
        for (int i = 1; i < argc; i++) selected = selected || std::strcmp(argv[i], c.name) == 0;
        if (!selected) continue;
        std::fprintf(stderr, "[ RUN  ] %s\n", c.name);
        const int before = rt_test::failures();
        try {
            c.fn();
        } catch (const rt_test::Abort&) {
        }
        std::fprintf(stderr, "[ %s ] %s\n", rt_test::failures() == before ? " OK " : "FAIL", c.name);
        run++;
    }
    std::fprintf(stderr, "%d cases, %d failures\n", run, rt_test::failures());
    return rt_test::failures() || run == 0 ? 1 : 0;
}
