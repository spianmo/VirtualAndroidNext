// SPDX-License-Identifier: GPL-2.0-or-later
//
// codegen-tier: the units tier from a page-set file. A page with a counted
// loop (adds, a load and a store per iteration, a call into the page) and a
// page whose recorded index is wrong are written as a page set; the tier
// registers the first and counts the second as bad; the guest code then runs
// in unit code (region entries counted) with the gadgets' result. A file cut
// short and one with another magic are refused.
#include <unistd.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "a64_asm.h"
#include "van/codegen.h"
#include "van/engine.h"

namespace {

int failures = 0;
#define EXPECT(c)                                                                  \
    do {                                                                           \
        if (!(c)) {                                                                \
            std::fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c); \
            ++failures;                                                            \
        }                                                                          \
    } while (0)

constexpr uint64_t kCode = 0x40000000, kData = 0x50000000;
alignas(4096) uint32_t g_page[1024];
alignas(4096) uint8_t g_data[4096];

int provider(void*, uint64_t va, uint32_t, van_page* out) {
    if (va == kCode) {
        out->host = g_page;
        out->prot = VAN_PROT_READ | VAN_PROT_EXEC;
        return 0;
    }
    if (va == kData) {
        out->host = g_data;
        out->prot = VAN_PROT_READ | VAN_PROT_WRITE;
        return 0;
    }
    return -1;
}

void put_page(std::vector<uint8_t>& f, const uint32_t* words, uint64_t index, std::vector<uint16_t> hints) {
    uint8_t head[16] = {};
    const uint32_t n = uint32_t(hints.size());
    std::memcpy(head, &index, 8);
    std::memcpy(head + 8, &n, 4);
    f.insert(f.end(), head, head + 16);
    hints.resize((hints.size() + 3) & ~size_t(3), 0);
    const auto* hb = reinterpret_cast<const uint8_t*>(hints.data());
    f.insert(f.end(), hb, hb + hints.size() * 2);
    const auto* pb = reinterpret_cast<const uint8_t*>(words);
    f.insert(f.end(), pb, pb + 4096);
}

bool write_file(const std::string& path, const std::vector<uint8_t>& f) {
    FILE* o = std::fopen(path.c_str(), "wb");
    if (!o) return false;
    const bool ok = std::fwrite(f.data(), 1, f.size(), o) == f.size();
    return std::fclose(o) == 0 && ok;
}

uint64_t run(van_engine* e, van_stats* st) {
    const van_mmu_ops ops{&provider};
    van_aspace* as = van_aspace_create(e, &ops, nullptr);
    van_cpu* cpu = van_cpu_create(e);
    van_cpu_set_aspace(cpu, as);
    std::memset(g_data, 0, sizeof g_data);
    van_cpu_state s;
    van_cpu_state_init(&s);
    s.pc = kCode;
    s.x[2] = kData;
    s.sp = kData + 4096;
    van_exit ex{};
    const uint32_t k = van_run(cpu, &s, 0, &ex);
    EXPECT(k == VAN_EXIT_BREAKPOINT);
    van_cpu_get_stats(cpu, st);
    uint64_t r = s.x[0] ^ (s.x[1] << 32);
    uint64_t mem = 0;
    std::memcpy(&mem, g_data + 8, 8);
    r ^= mem * 0x9e3779b97f4a7c15ull;
    van_cpu_destroy(cpu);
    van_aspace_destroy(as);
    return r;
}

}  // namespace

int main() {
    using namespace a64;
    for (uint32_t& w : g_page) w = a64::brk(1);
    // x0 = sum, x1 = counter; loop 1000 times: x0 += x1; [x2+8] = x0; bl f
    std::vector<uint32_t> c = {
        movz(0, 0), movz(1, 1000),
        // loop:
        addr(0, 0, 1), str_u(3, 0, 2, 8), bl(4), subsi(1, 1, 1), bcond(NE, -4),
        a64::brk(0),
        // f: ldr x3, [x2, #8]; add x0, x3, #1; ret
        ldr_u(3, 3, 2, 8), addi(0, 3, 1), ret()};
    std::memcpy(g_page, c.data(), c.size() * 4);
    const uint64_t index = van_code_hash(g_page, 1024);
    char tmpl[] = "/tmp/codegen-tier-XXXXXX";
    const int fd = mkstemp(tmpl);
    if (fd < 0) return 1;
    close(fd);
    const std::string path = tmpl;

    std::vector<uint8_t> f(16, 0);
    std::memcpy(f.data(), VAN_CODEGEN_PAGESET_MAGIC, 8);
    const uint32_t two = 2;
    std::memcpy(f.data() + 8, &two, 4);
    put_page(f, g_page, index, {0, 8});
    put_page(f, g_page, index ^ 1, {0});  // its words do not match its index
    EXPECT(write_file(path, f));

    van_engine* gadgets = van_engine_create(nullptr);
    van_stats s0{};
    const uint64_t want = run(gadgets, &s0);
    van_engine_destroy(gadgets);

    for (uint32_t map : {VAN_UNIT_MAP_PINNED, VAN_UNIT_MAP_STATE}) {
        van_engine* e = van_engine_create(nullptr);
        char err[256] = {};
        van_codegen_tier* t = van_codegen_tier_load(e, path.c_str(), map, err, sizeof err);
        EXPECT(t);
        if (t) {
            const van_codegen_tier_info* i = van_codegen_tier_info_of(t);
            EXPECT(i->pages == 2 && i->bad_pages == 1 && i->units == 1 && i->failed == 0);
            EXPECT(i->covered_words == c.size() - 1);  // all but the BRK
            EXPECT(i->code_bytes > 0);
            // words 5-6 (after the call) are no hint: the cold part
            EXPECT(i->hot_bytes > 0 && i->hot_bytes < i->code_bytes);
            van_stats s1{};
            const uint64_t got = run(e, &s1);
            EXPECT(got == want);
            EXPECT(s1.rgn_enters >= 1);
            EXPECT(s1.insns_entered < s0.insns_entered + 64);
        }
        van_engine_destroy(e);
        van_codegen_tier_destroy(t);
    }
    // refused files
    {
        van_engine* e = van_engine_create(nullptr);
        char err[256] = {};
        std::vector<uint8_t> cut(f.begin(), f.end() - 100);
        EXPECT(write_file(path, cut));
        EXPECT(!van_codegen_tier_load(e, path.c_str(), VAN_UNIT_MAP_PINNED, err, sizeof err));
        EXPECT(std::strstr(err, "cut short"));
        std::vector<uint8_t> other = f;
        other[0] = 'X';
        EXPECT(write_file(path, other));
        EXPECT(!van_codegen_tier_load(e, path.c_str(), VAN_UNIT_MAP_PINNED, err, sizeof err));
        EXPECT(!van_codegen_tier_load(e, "/nonexistent/pages", VAN_UNIT_MAP_PINNED, err, sizeof err));
        van_engine_destroy(e);
    }
    unlink(path.c_str());
    if (failures) {
        std::fprintf(stderr, "codegen-tier: %d failures\n", failures);
        return 1;
    }
    std::printf("codegen-tier: ok\n");
    return 0;
}
