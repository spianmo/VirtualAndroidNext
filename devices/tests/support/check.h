// SPDX-License-Identifier: GPL-2.0-or-later
//
// A minimal test harness: TEST(name) registers a case, CHECK*/REQUIRE*
// record failures, main() runs every case and returns non-zero on failure.
#pragma once

#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace van_test {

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
    std::fprintf(stderr, "%s:%d: FAILED: %s\n", file, line, what.c_str());
    failures()++;
}

inline std::string hex(uint64_t v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%" PRIx64, v);
    return buf;
}

}  // namespace van_test

#define VAN_TEST_CAT2(a, b) a##b
#define VAN_TEST_CAT(a, b) VAN_TEST_CAT2(a, b)

#define TEST(name)                                                                 \
    static void name();                                                            \
    static van_test::Register VAN_TEST_CAT(register_, name)(#name, &name);         \
    static void name()

#define CHECK(cond)                                                \
    do {                                                           \
        if (!(cond)) van_test::fail(__FILE__, __LINE__, #cond);    \
    } while (0)

#define CHECK_EQ(a, b)                                                                          \
    do {                                                                                        \
        const auto va_ = (a);                                                                   \
        const auto vb_ = (b);                                                                   \
        if (!(va_ == vb_)) {                                                                    \
            van_test::fail(__FILE__, __LINE__,                                                  \
                           std::string(#a " == " #b " (") + van_test::hex(static_cast<uint64_t>(va_)) + \
                               " vs " + van_test::hex(static_cast<uint64_t>(vb_)) + ")");       \
        }                                                                                       \
    } while (0)

#define CHECK_STR(a, b)                                                                     \
    do {                                                                                    \
        const std::string va_ = (a);                                                        \
        const std::string vb_ = (b);                                                        \
        if (va_ != vb_) {                                                                   \
            van_test::fail(__FILE__, __LINE__, std::string(#a " == " #b " (\"") + va_ +      \
                                                   "\" vs \"" + vb_ + "\")");               \
        }                                                                                   \
    } while (0)

// Stops the current case on failure.
#define REQUIRE(cond)                                              \
    do {                                                           \
        if (!(cond)) {                                             \
            van_test::fail(__FILE__, __LINE__, #cond);             \
            throw van_test::Abort{};                               \
        }                                                          \
    } while (0)

int main(int argc, char** argv)
{
    const char* only = argc > 1 ? argv[1] : nullptr;
    int run = 0;
    for (const van_test::Case& c : van_test::cases()) {
        if (only && std::strcmp(only, c.name) != 0) continue;
        const int before = van_test::failures();
        try {
            c.fn();
        } catch (const van_test::Abort&) {
        }
        std::printf("%s %s\n", van_test::failures() == before ? "ok  " : "FAIL", c.name);
        run++;
    }
    std::printf("%d cases, %d failed checks\n", run, van_test::failures());
    return van_test::failures() || run == 0 ? 1 : 0;
}
