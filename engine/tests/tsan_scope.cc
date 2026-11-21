// SPDX-License-Identifier: GPL-2.0-or-later
//
// The scope of the tests' ThreadSanitizer suppressions
// (tsan_suppressions.cc), in a ThreadSanitizer build only: they hide races
// on guest memory and nothing else. Two vCPUs of one address space run at
// once, with no synchronization between them after their first dispatch:
//   - guest_races_are_suppressed: both store to and load from the same guest
//     bytes through every slow-path copy (GPR and vector accesses across a
//     page boundary, a structure store and load across it through the bounce
//     buffer, DC ZVA of lines on two pages that share a TLB entry, so that
//     each misses); no report may remain;
//   - provider_races_are_reported: both miss the TLB on fresh pages from a
//     load, so the slow path calls the provider, whose translate() bumps a
//     plain counter for data pages; that race must be reported although its
//     stacks pass through van_h_mem (a suppression naming the slow paths
//     would hide it).
// Reports are counted with the runtime's __tsan_on_report hook, which sees
// only those that were not suppressed.
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <vector>

#include "a64_asm.h"
#include "check.h"
#include "van/engine.h"
#include "van_offsets.h"

using namespace a64;

namespace {

std::atomic<int> g_reports{0};

constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kShared = 0x411000;  // boundary between two shared data pages
constexpr uint64_t kZero = 0x410000;    // a DC ZVA line on the first of them
constexpr uint64_t kZero2 = kZero + (uint64_t(VAN_TLB_ENTRIES) << VAN_GUEST_PAGE_SHIFT);  // its TLB entry
constexpr uint64_t kFresh = 0x10000000; // pages each touched once per vCPU
constexpr uint32_t kFreshPages = 2048;
constexpr uint64_t kIters = 2000;

struct Rig {
    std::map<uint64_t, std::pair<uint8_t*, uint32_t>> pages;  // read-only once built
    bool count_calls = false;  // set before the vCPUs start
    long calls = 0;  // data-page lookups; racy when count_calls: the provider bug the test needs
    van_engine* e = nullptr;
    van_aspace* as = nullptr;

    static int translate(void* ctx, uint64_t va, uint32_t, van_page* out) {
        auto* g = static_cast<Rig*>(ctx);
        if (g->count_calls && va >= kFresh) g->calls++;  // from the data slow path only
        auto it = g->pages.find(va);
        if (it == g->pages.end()) return -1;
        out->host = it->second.first;
        out->prot = it->second.second;
        return 0;
    }
    uint8_t* map(uint64_t va, uint32_t prot) {
        auto* h = static_cast<uint8_t*>(std::aligned_alloc(VAN_GUEST_PAGE_SIZE, VAN_GUEST_PAGE_SIZE));
        std::memset(h, 0, VAN_GUEST_PAGE_SIZE);
        pages[va] = {h, prot};
        return h;
    }
    explicit Rig(const std::vector<uint32_t>& code) {
        uint8_t* c = map(kCode, VAN_PROT_READ | VAN_PROT_EXEC);
        std::memcpy(c, code.data(), code.size() * 4);
        e = van_engine_create(nullptr);
        const van_mmu_ops ops{&Rig::translate};
        as = van_aspace_create(e, &ops, this);
    }
    ~Rig() {
        van_engine_destroy(e);
        for (auto& [va, p] : pages) std::free(p.first);
    }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    // Runs the code on two vCPUs at once from the same initial state; returns
    // the reports raised meanwhile. Each vCPU must leave through its SVC.
    int run_two(const van_cpu_state& init, uint64_t min_slow_accesses) {
        const int before = g_reports.load();
        van_cpu* cpu[2];
        uint32_t kind[2] = {0, 0};
        for (van_cpu*& c : cpu) {
            c = van_cpu_create(e);
            van_cpu_set_aspace(c, as);
        }
        std::thread t[2];
        for (int i = 0; i < 2; ++i)
            t[i] = std::thread([&, i] {
                van_cpu_state s = init;
                van_exit ex{};
                kind[i] = van_run(cpu[i], &s, 0, &ex);
            });
        for (std::thread& x : t) x.join();
        for (int i = 0; i < 2; ++i) {
            CHECK_EQ(kind[i], VAN_EXIT_SYSCALL);
            van_stats st{};
            van_cpu_get_stats(cpu[i], &st);
            CHECK(st.slow_accesses >= min_slow_accesses);
        }
        return g_reports.load() - before;
    }
};

uint32_t stur_q(uint32_t rt, uint32_t rn, int32_t off) {
    return 0x3C800000u | ((uint32_t(off) & 0x1ff) << 12) | (rn << 5) | rt;
}
uint32_t ldur_q(uint32_t rt, uint32_t rn, int32_t off) {
    return 0x3CC00000u | ((uint32_t(off) & 0x1ff) << 12) | (rn << 5) | rt;
}
uint32_t st1_2x16b(uint32_t rt, uint32_t rn) { return 0x4C00A000u | (rn << 5) | rt; }
uint32_t ld1_2x16b(uint32_t rt, uint32_t rn) { return 0x4C40A000u | (rn << 5) | rt; }

}  // namespace

extern "C" void __tsan_on_report(const void* report);
extern "C" void __tsan_on_report(const void*) { g_reports.fetch_add(1); }

TEST(guest_races_are_suppressed) {
    // x2 = the page boundary, x6 = x2 - 16, x7 and x8 = the DC ZVA lines, x3 = count
    Rig g({
        /* 0 L: */ stur(3, 1, 2, -4),  // 8 bytes across the boundary (van_h_mem)
        /* 1    */ ldur(3, 4, 2, -4),
        /* 2    */ stur_q(0, 2, -8),   // 16 bytes across it (van_h_mem, vector)
        /* 3    */ ldur_q(1, 2, -8),
        /* 4    */ st1_2x16b(0, 6),    // 32 bytes across it (van_h_addr, van_h_commit)
        /* 5    */ ld1_2x16b(2, 6),
        /* 6    */ dc_zva(7),          // write-TLB misses: van_h_dc_zva
        /* 7    */ dc_zva(8),
        /* 8    */ subsi(3, 3, 1),
        /* 9    */ bcond(NE, -9),
        /* 10   */ svc(0),
    });
    g.map(kShared - VAN_GUEST_PAGE_SIZE, VAN_PROT_READ | VAN_PROT_WRITE);
    g.map(kShared, VAN_PROT_READ | VAN_PROT_WRITE);
    g.map(kZero2, VAN_PROT_READ | VAN_PROT_WRITE);
    van_cpu_state init;
    van_cpu_state_init(&init);
    init.pc = kCode;
    init.x[1] = 0x0123456789abcdefull;
    init.x[2] = kShared;
    init.x[3] = kIters;
    init.x[6] = kShared - 16;
    init.x[7] = kZero;
    init.x[8] = kZero2;
    CHECK_EQ(g.run_two(init, 6 * kIters), 0);
}

TEST(provider_races_are_reported) {
    Rig g({
        /* 0 L: */ ldr_u(3, 1, 2, 0),   // a TLB miss on every page (van_h_mem)
        /* 1    */ addi(2, 2, 1, true, true),
        /* 2    */ subsi(3, 3, 1),
        /* 3    */ bcond(NE, -3),
        /* 4    */ svc(0),
    });
    for (uint32_t i = 0; i < kFreshPages; ++i)
        g.map(kFresh + uint64_t(i) * VAN_GUEST_PAGE_SIZE, VAN_PROT_READ | VAN_PROT_WRITE);
    g.count_calls = true;
    van_cpu_state init;
    van_cpu_state_init(&init);
    init.pc = kCode;
    init.x[2] = kFresh;
    init.x[3] = kFreshPages;
    CHECK(g.run_two(init, kFreshPages) >= 1);
}

int main(int argc, char** argv) {
    const int rc = check::run_all(argc, argv);
    // The expected reports would make the runtime's exit handler replace the
    // status with its exitcode; this process's verdict is its own.
    std::fflush(stdout);
    std::fflush(stderr);
    std::_Exit(rc);
}
