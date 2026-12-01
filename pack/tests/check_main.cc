// SPDX-License-Identifier: GPL-2.0-or-later
//
// usage: van_pack_unit_tests [group...]
#include <cstdio>
#include <exception>
#include <filesystem>
#include <set>
#include <string>

#include "check.h"

namespace pt {

std::vector<Case> &registry()
{
    static std::vector<Case> r;
    return r;
}

void fail(const char *file, int line, const std::string &msg)
{
    throw Failure{std::filesystem::path(file).filename().string() + ":" + std::to_string(line) + ": " + msg};
}

} // namespace pt

int main(int argc, char **argv)
{
    std::set<std::string> groups;
    for (int i = 1; i < argc; i++)
        groups.insert(argv[i]);
    std::set<std::string> known;
    for (const pt::Case &c : pt::registry())
        known.insert(c.group);
    for (const std::string &g : groups) {
        if (!known.count(g)) {
            std::fprintf(stderr, "no test group '%s'\n", g.c_str());
            return 2;
        }
    }
    int run = 0, failed = 0;
    for (const pt::Case &c : pt::registry()) {
        if (!groups.empty() && !groups.count(c.group))
            continue;
        run++;
        try {
            c.fn();
            std::printf("ok   %s.%s\n", c.group, c.name);
        } catch (const pt::Failure &f) {
            failed++;
            std::printf("FAIL %s.%s: %s\n", c.group, c.name, f.what.c_str());
        } catch (const std::exception &e) {
            failed++;
            std::printf("FAIL %s.%s: exception %s\n", c.group, c.name, e.what());
        }
    }
    std::printf("%d run, %d failed\n", run, failed);
    return failed || !run ? 1 : 0;
}
