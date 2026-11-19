// SPDX-License-Identifier: GPL-2.0-or-later
//
// usage: van_images_unit_tests --fixtures DIR --profiles DIR [group...]
#include <cstring>
#include <iostream>
#include <set>

#include "check.hpp"

namespace fs = std::filesystem;

namespace vt {

namespace {
fs::path g_fixtures, g_profiles, g_scratch;
}

std::vector<Case> &registry()
{
    static std::vector<Case> r;
    return r;
}

void fail(const char *file, int line, const std::string &msg)
{
    throw Failure{std::string(fs::path(file).filename().string()) + ":" + std::to_string(line) +
                  ": " + msg};
}

const fs::path &fixtures() { return g_fixtures; }
const fs::path &profiles_dir() { return g_profiles; }

fs::path scratch(const std::string &name)
{
    fs::path p = g_scratch / name;
    std::error_code ec;
    fs::remove_all(p, ec);
    fs::create_directories(p);
    return p;
}

} // namespace vt

int main(int argc, char **argv)
{
    std::set<std::string> groups;
    for (int i = 1; i < argc; i++) {
        if (!std::strcmp(argv[i], "--fixtures") && i + 1 < argc)
            vt::g_fixtures = argv[++i];
        else if (!std::strcmp(argv[i], "--profiles") && i + 1 < argc)
            vt::g_profiles = argv[++i];
        else
            groups.insert(argv[i]);
    }
    const char *s = std::getenv("VAN_TEST_SCRATCH");
    vt::g_scratch = s && *s ? fs::path(s) : fs::temp_directory_path() / "van_images_unit_tests";
    fs::create_directories(vt::g_scratch);

    int run = 0, failed = 0;
    std::set<std::string> seen;
    for (const auto &c : vt::registry()) {
        seen.insert(c.group);
        if (!groups.empty() && !groups.count(c.group))
            continue;
        run++;
        try {
            c.fn();
            std::cout << "ok   " << c.group << "." << c.name << "\n";
        } catch (const vt::Failure &f) {
            failed++;
            std::cout << "FAIL " << c.group << "." << c.name << ": " << f.what << "\n";
        } catch (const std::exception &e) {
            failed++;
            std::cout << "FAIL " << c.group << "." << c.name << ": exception: " << e.what() << "\n";
        }
    }
    for (const auto &g : groups)
        if (!seen.count(g)) {
            std::cout << "FAIL unknown test group " << g << "\n";
            failed++;
        }
    std::cout << run << " tests, " << failed << " failed\n";
    return failed || run == 0 ? 1 : 0;
}
