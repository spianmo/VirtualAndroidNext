// SPDX-License-Identifier: GPL-2.0-or-later
//
// A tiny test registry for the images unit tests: TEST(group, name) defines a
// case; main(argv) runs the groups named on the command line (all if none).
#pragma once

#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace vt {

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

// Paths the test binary receives: the source fixtures, the profiles and a
// private scratch directory (VAN_TEST_SCRATCH).
const std::filesystem::path &fixtures();
const std::filesystem::path &profiles_dir();
std::filesystem::path scratch(const std::string &name);   // fresh, empty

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

} // namespace vt

#define VT_CAT2(a, b) a##b
#define VT_CAT(a, b) VT_CAT2(a, b)
#define TEST(group, name)                                                                  \
    static void VT_CAT(test_, VT_CAT(group, VT_CAT(_, name)))();                           \
    static vt::Register VT_CAT(reg_, VT_CAT(group, VT_CAT(_, name)))(                      \
        #group, #name, &VT_CAT(test_, VT_CAT(group, VT_CAT(_, name))));                    \
    static void VT_CAT(test_, VT_CAT(group, VT_CAT(_, name)))()

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond))                                                                       \
            vt::fail(__FILE__, __LINE__, "CHECK(" #cond ")");                              \
    } while (0)

#define CHECK_EQ(a, b)                                                                     \
    do {                                                                                   \
        const auto vt_a = (a);                                                             \
        const auto vt_b = (b);                                                             \
        if (!(vt_a == vt_b))                                                               \
            vt::fail(__FILE__, __LINE__,                                                   \
                     "CHECK_EQ(" #a ", " #b "): " + vt::describe(vt_a, vt_b));             \
    } while (0)

#define CHECK_THROWS(expr)                                                                 \
    do {                                                                                   \
        bool vt_threw = false;                                                             \
        try {                                                                              \
            (void)(expr);                                                                  \
        } catch (const std::exception &) {                                                 \
            vt_threw = true;                                                               \
        }                                                                                  \
        if (!vt_threw)                                                                     \
            vt::fail(__FILE__, __LINE__, "CHECK_THROWS(" #expr "): no exception");         \
    } while (0)

#define CHECK_THROWS_WITH(expr, substring)                                                 \
    do {                                                                                   \
        std::string vt_msg;                                                                \
        bool vt_threw = false;                                                             \
        try {                                                                              \
            (void)(expr);                                                                  \
        } catch (const std::exception &e) {                                                \
            vt_threw = true;                                                               \
            vt_msg = e.what();                                                             \
        }                                                                                  \
        if (!vt_threw)                                                                     \
            vt::fail(__FILE__, __LINE__, "CHECK_THROWS_WITH(" #expr "): no exception");    \
        if (vt_msg.find(substring) == std::string::npos)                                   \
            vt::fail(__FILE__, __LINE__, "exception '" + vt_msg + "' lacks '" +            \
                                             std::string(substring) + "'");                \
    } while (0)
