// SPDX-License-Identifier: GPL-2.0-or-later
//
// A tiny test registry for pack/'s unit tests: TEST(group, name) defines a
// case; main runs the groups named on the command line (all if none).
#pragma once

#include <cstdio>
#include <sstream>
#include <string>
#include <vector>

namespace pt {

struct Case {
    const char *group;
    const char *name;
    void (*fn)();
};

std::vector<Case> &registry();

struct Register {
    Register(const char *g, const char *n, void (*fn)()) { registry().push_back({g, n, fn}); }
};

struct Failure {
    std::string what;
};

[[noreturn]] void fail(const char *file, int line, const std::string &msg);

template <class T> void print(std::ostream &os, const T &v)
{
    if constexpr (requires { os << v; })
        os << v;
    else
        os << "<value>";
}

template <class A, class B> std::string describe(const A &a, const B &b)
{
    std::ostringstream os;
    os << "'";
    print(os, a);
    os << "' vs '";
    print(os, b);
    os << "'";
    return os.str();
}

} // namespace pt

#define PT_CAT2(a, b) a##b
#define PT_CAT(a, b) PT_CAT2(a, b)
#define TEST(group, name)                                                                  \
    static void PT_CAT(test_, PT_CAT(group, PT_CAT(_, name)))();                           \
    static pt::Register PT_CAT(reg_, PT_CAT(group, PT_CAT(_, name)))(                      \
        #group, #name, &PT_CAT(test_, PT_CAT(group, PT_CAT(_, name))));                    \
    static void PT_CAT(test_, PT_CAT(group, PT_CAT(_, name)))()

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond))                                                                       \
            pt::fail(__FILE__, __LINE__, "CHECK(" #cond ")");                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const auto pt_a = (a);                                                             \
        const auto pt_b = (b);                                                             \
        if (!(pt_a == pt_b))                                                               \
            pt::fail(__FILE__, __LINE__,                                                   \
                     "CHECK_EQ(" #a ", " #b "): " + pt::describe(pt_a, pt_b));             \
    } while (0)

// a call that returns bool and sets `error`: must succeed
#define CHECK_OK(call, error)                                                              \
    do {                                                                                   \
        if (!(call))                                                                       \
            pt::fail(__FILE__, __LINE__, std::string("CHECK_OK(" #call "): ") + (error));  \
    } while (0)
