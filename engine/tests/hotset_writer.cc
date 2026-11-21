// SPDX-License-Identifier: GPL-2.0-or-later
//
// Writes the hot set of a small guest program for engine-hotset: a loop of
// N iterations in a declared file mapping ("/lib/libloop.so" at file offset
// 0x2000) that calls a function in anonymous memory.
//
//   engine_hotset_writer OUT N
#include <cstdio>
#include <cstdlib>
#include <string>

#include "guest.h"
#include "hotset.h"

using namespace a64;

int main(int argc, char** argv) {
    if (argc != 3) {
        std::fprintf(stderr, "usage: engine_hotset_writer OUT N\n");
        return 2;
    }
    const uint64_t n = std::strtoull(argv[2], nullptr, 0);
    van_engine_config cfg{};
    cfg.flags = VAN_ENGINE_F_PROFILE;
    testenv::Guest g(&cfg);
    constexpr uint64_t kCode = 0x400000, kFn = 0x500000;
    std::vector<uint32_t> c;
    li(c, 0, n);                                    // A: li x0, N
    const int32_t top = int32_t(c.size());
    c.push_back(addi(1, 1, 1));                     // L: add x1, x1, #1
    c.push_back(bl(int32_t((kFn - kCode) / 4) - int32_t(c.size())));  // bl F
    c.push_back(subsi(0, 0, 1));                    //    subs x0, x0, #1
    c.push_back(bcond(NE, top - int32_t(c.size())));//    b.ne L
    c.push_back(svc(0));
    g.load(kCode, c);
    g.load(kFn, {addi(2, 2, 1), ret()});            // F: add x2, x2, #1; ret
    const std::string name = "/lib/libloop.so";
    const uint64_t id = van::hotset::path_id(name);
    if (van_aspace_map_file(g.as, kCode, VAN_GUEST_PAGE_SIZE, id, 0x2000) != 0) return 1;
    if (g.run(kCode) != VAN_EXIT_SYSCALL || g.st.x[1] != n || g.st.x[2] != n) {
        std::fprintf(stderr, "engine_hotset_writer: wrong result\n");
        return 1;
    }
    const std::string text = van::hotset::text(g.e, {{id, name}});
    FILE* f = std::fopen(argv[1], "w");
    if (!f || std::fwrite(text.data(), 1, text.size(), f) != text.size() || std::fclose(f) != 0) {
        std::perror(argv[1]);
        return 1;
    }
    return 0;
}
