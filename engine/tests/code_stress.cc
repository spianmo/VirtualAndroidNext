// SPDX-License-Identifier: GPL-2.0-or-later
//
// Multi-threaded stress test for code invalidation while vCPUs run, in the
// pattern of ART's JIT: in one address space,
//   - runner vCPUs loop over chained blocks, BL/RET and BLR on a code page
//     (A) and call a function on a writable code page (C);
//   - synchronized runners read the version the writer published, execute
//     ISB behind a control dependency on it, and call the function through
//     the indirect table (BLR) and a direct link (BL);
//   - a writer vCPU keeps rewriting that function to `movz x0, #k; ret`
//     with increasing k, completes each version with DC CVAU, DSB, IC IVAU,
//     DSB, ISB, and then publishes k in a data word;
//   - an invalidator vCPU loops on IC IVAU of A and C;
//   - a host thread calls van_engine_invalidate_code() on A and posts
//     interrupts at random.
// Oracles, from the architecture's rules for cross-modifying code (Arm ARM
// B2.2.5; the instruction-fetch model of Simner et al., ESOP 2020):
//   - a runner never runs a version older than the newest it ran minus one:
//     version k was stored after the IC IVAU that completed version k-1
//     (MP.FF+cachesync+fpo); fetches are not coherent otherwise (CoFF), so
//     running k-1 after k is allowed and only counted;
//   - a synchronized runner never runs a version older than the one it read
//     before its ISB (MP.RF+cachesync+ctrl-isb);
//   - iteration counts are exact, no version exceeds the last one, and once
//     the writer is done every vCPU runs the last version.
//
//   engine_code_stress [--runners R] [--sync-runners S] [--iters N] [--seconds S]
//                      [--jitter]
// --jitter (engine_code_stress_jitter only, built on van_engine_hooked) adds
// random delays at the engine's interleaving points.
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <vector>

#include "a64_asm.h"
#include "van/engine.h"
#if defined(VAN_ENGINE_TEST_HOOKS)
#include "internal.h"
#endif

using namespace a64;

namespace {

constexpr uint64_t kPageA = 0x400000;   // runner loops and their callee
constexpr uint64_t kSync = kPageA + 0x200;  // synchronized runner loop
constexpr uint64_t kPageB = 0x401000;   // invalidator loop
constexpr uint64_t kPageC = 0x402000;   // the rewritten function (RWX)
constexpr uint64_t kPageW = 0x403000;   // writer loop
constexpr uint64_t kPageD = 0x404000;   // the published version (data)

struct Mem {
    std::map<uint64_t, std::pair<uint8_t*, uint32_t>> pages;  // read-only after setup
    static int translate(void* ctx, uint64_t va, uint32_t, van_page* out) {
        auto* m = static_cast<Mem*>(ctx);
        auto it = m->pages.find(va);
        if (it == m->pages.end()) return -1;
        out->host = it->second.first;
        out->prot = it->second.second;
        return 0;
    }
};

void put(uint8_t* page, const std::vector<uint32_t>& w) { std::memcpy(page, w.data(), w.size() * 4); }

// Runner: x9 iterations, x5 = &function (page C); counts in x2 (loop) and
// x3 (callee on page A); x6 the newest version run, x14 the previous call's;
// x7 counts versions older than x6 - 1, x8 versions older than the previous
// call's (allowed when they are x6 - 1).
std::vector<uint32_t> runner() {
    return {
        /* 0  L:   */ addi(2, 2, 1),
        /* 1       */ b(1),
        /* 2  M:   */ blr(5),
        /* 3       */ addi(10, 0, 1),
        /* 4       */ cmpr(10, 6),
        /* 5       */ bcond(CS, 2),          // b.hs: x0 + 1 >= x6
        /* 6       */ addi(7, 7, 1),
        /* 7       */ cmpr(0, 14),
        /* 8       */ bcond(CS, 2),          // b.hs: x0 >= x14
        /* 9       */ addi(8, 8, 1),
        /* 10      */ mov(14, 0),
        /* 11      */ cmpr(0, 6),
        /* 12      */ bcond(CC, 2),          // b.lo: x0 < x6
        /* 13      */ mov(6, 0),
        /* 14      */ bl(4),                 // F
        /* 15      */ subsi(9, 9, 1),
        /* 16      */ bcond(NE, -16),        // b.ne L
        /* 17      */ svc(0),
        /* 18 F:   */ addi(3, 3, 1),
        /* 19      */ ret(),
    };
}

// Synchronized runner: x9 iterations, x12 = &published version, x5 =
// &function; x2 counts iterations, x7 calls (direct BL and BLR through the
// table) that ran a version older than the one read before the ISB (x11).
std::vector<uint32_t> sync_runner() {
    return {
        /* 0  L:  */ ldr_u(3, 11, 12, 0),
        /* 1      */ cbnz(11, 1),            // control dependency into the ISB
        /* 2      */ isb(),
        /* 3      */ blr(5),
        /* 4      */ cmpr(0, 11),
        /* 5      */ bcond(CS, 2),           // b.hs
        /* 6      */ addi(7, 7, 1),
        /* 7      */ bl(int32_t((kPageC - (kSync + 7 * 4)) / 4)),
        /* 8      */ cmpr(0, 11),
        /* 9      */ bcond(CS, 2),           // b.hs
        /* 10     */ addi(7, 7, 1),
        /* 11     */ addi(2, 2, 1),
        /* 12     */ subsi(9, 9, 1),
        /* 13     */ bcond(NE, -13),         // b.ne L
        /* 14     */ svc(0),
    };
}

// Invalidator: x9 iterations of IC IVAU on x1 (page A) and x4 (page C).
std::vector<uint32_t> invalidator() {
    return {ic_ivau(1), ic_ivau(4), subsi(9, 9, 1), bcond(NE, -3), svc(0)};
}

// Writer: x9 versions; x13 = &function, x12 = MOVZ X0 opcode, x10 = k,
// x14 = &published version.
std::vector<uint32_t> writer() {
    return {
        /* 0 L: */ addi(10, 10, 1),
        /* 1    */ 0xAA0A158Bu,              // orr x11, x12, x10, lsl #5
        /* 2    */ str_u(2, 11, 13, 0),      // str w11, [x13]
        /* 3    */ 0xD50B7B2Du,              // dc cvau, x13
        /* 4    */ 0xD5033B9Fu,              // dsb ish
        /* 5    */ ic_ivau(13),
        /* 6    */ 0xD5033B9Fu,              // dsb ish
        /* 7    */ isb(),
        /* 8    */ str_u(3, 10, 14, 0),      // str x10, [x14]
        /* 9    */ subsi(9, 9, 1),
        /* 10   */ bcond(NE, -10),           // b.ne L
        /* 11   */ svc(0),
    };
}

#if defined(VAN_ENGINE_TEST_HOOKS)
// --jitter: busy-wait delays at the interleaving points on page C, by role,
// to widen the windows of the races between translation and invalidation:
// runners that read the code late or publish late, a writer that stores
// late after a completed IC IVAU or invalidates late after a store, and an
// invalidator that invalidates late (fewer translations race with it). The
// mix makes a runner run version k-1 after version k in roughly one run in
// seven (`calls ran an older version`). Integer-only (hooks run under the
// guest FPCR).
enum class Role : uint8_t { kLateReader, kLatePublisher, kWriter, kOther };
std::vector<std::pair<van_cpu*, Role>> g_roles;  // read-only while vCPUs run
std::atomic<uint64_t> g_seed{0x2545F4914F6CDD1Dull};
thread_local uint64_t t_rnd = 0;

uint64_t next_rnd() {
    uint64_t r = t_rnd;
    if (!r) r = g_seed.fetch_add(0x9e3779b97f4a7c15ull, std::memory_order_relaxed) | 1;
    r ^= r << 13;
    r ^= r >> 7;
    r ^= r << 17;
    t_rnd = r;
    return r;
}

void spin_ns(uint64_t ns) {
    const auto end = std::chrono::steady_clock::now() + std::chrono::nanoseconds(ns);
    while (std::chrono::steady_clock::now() < end) __asm__ volatile("yield");
}

void jitter(van::TestPoint p, van_cpu* c, uint64_t va) {
    if ((va & ~0xfffull) != kPageC) return;
    Role role = Role::kOther;
    for (const auto& [cpu, r] : g_roles)
        if (cpu == c) role = r;
    using P = van::TestPoint;
    const uint64_t r = next_rnd();
    uint64_t max_ns = 0;
    switch (role) {
    case Role::kLateReader: max_ns = p == P::kCodeGenRead ? 30000 : 0; break;
    case Role::kLatePublisher: max_ns = p == P::kTranslated ? 30000 : 0; break;
    case Role::kWriter: max_ns = p == P::kIcIvau ? 50000 : p == P::kIcIvauDone ? 10000 : 0; break;
    case Role::kOther: max_ns = p == P::kIcIvau ? 20000 : 2000; break;
    }
    if (max_ns && r % 4 != 0) spin_ns(200 + (r >> 8) % max_ns);
}
#endif

}  // namespace

int main(int argc, char** argv) {
    int runners = 4, sync_runners = 2;
    uint64_t iters = 200000;
    int seconds = 60;
    bool use_jitter = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--runners") && i + 1 < argc) runners = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--sync-runners") && i + 1 < argc) sync_runners = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--iters") && i + 1 < argc) iters = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--jitter")) use_jitter = true;
        else {
            std::fprintf(stderr,
                         "usage: %s [--runners R] [--sync-runners S] [--iters N] [--seconds S] [--jitter]\n",
                         argv[0]);
            return 2;
        }
    }
    if (runners < 0 || sync_runners < 0 || iters == 0) {
        std::fprintf(stderr, "%s: bad counts\n", argv[0]);
        return 2;
    }
#if !defined(VAN_ENGINE_TEST_HOOKS)
    if (use_jitter) {
        std::fprintf(stderr, "%s: --jitter needs the test-hook build (engine_code_stress_jitter)\n", argv[0]);
        return 2;
    }
#endif
    const uint64_t versions = iters / 8 < 60000 ? iters / 8 + 1 : 60000;  // k fits MOVZ's imm16
    Mem mem;
    std::vector<uint8_t*> owned;
    auto page = [&](uint64_t va, uint32_t prot) {
        auto* h = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
        std::memset(h, 0, 4096);
        owned.push_back(h);
        mem.pages[va] = {h, prot};
        return h;
    };
    const uint32_t rx = VAN_PROT_READ | VAN_PROT_EXEC;
    uint8_t* a = page(kPageA, rx);
    put(a, runner());
    put(a + (kSync - kPageA), sync_runner());
    put(page(kPageB, rx), invalidator());
    uint8_t* fn = page(kPageC, rx | VAN_PROT_WRITE);
    put(fn, {movz(0, 0), ret()});
    put(page(kPageW, rx), writer());
    page(kPageD, VAN_PROT_READ | VAN_PROT_WRITE);

    van_engine_config cfg{};
    cfg.max_block_insns = 4;  // more blocks, links and transitions
    van_engine* e = van_engine_create(&cfg);
    const van_mmu_ops ops{&Mem::translate};
    van_aspace* as = van_aspace_create(e, &ops, &mem);
    const int observers = runners + sync_runners;
    const int inv = observers, wr = observers + 1, nthreads = observers + 2;
    std::vector<van_cpu*> cpus;
    for (int t = 0; t < nthreads; ++t) {
        cpus.push_back(van_cpu_create(e));
        van_cpu_set_aspace(cpus.back(), as);
    }
    std::vector<van_cpu_state> st(static_cast<size_t>(nthreads));
    for (int t = 0; t < nthreads; ++t) {
        van_cpu_state& s = st[size_t(t)];
        van_cpu_state_init(&s);
        if (t < runners) {
            s.pc = kPageA;
            s.x[9] = iters;
            s.x[5] = kPageC;
        } else if (t < observers) {
            s.pc = kSync;
            s.x[9] = iters;
            s.x[5] = kPageC;
            s.x[12] = kPageD;
        } else if (t == inv) {
            s.pc = kPageB;
            s.x[9] = iters;
            s.x[1] = kPageA;
            s.x[4] = kPageC;
        } else {
            s.pc = kPageW;
            s.x[9] = versions;
            s.x[12] = movz(0, 0);
            s.x[13] = kPageC;
            s.x[14] = kPageD;
        }
    }
#if defined(VAN_ENGINE_TEST_HOOKS)
    if (use_jitter) {
        for (int t = 0; t < nthreads; ++t)
            g_roles.push_back({cpus[size_t(t)], t == wr                      ? Role::kWriter
                                                : t < observers && t % 2 == 0 ? Role::kLateReader
                                                : t < observers               ? Role::kLatePublisher
                                                                              : Role::kOther});
        van::test_hook.store(&jitter, std::memory_order_release);
    }
#endif
    std::atomic<int> finished{0}, failed{0};
    std::atomic<uint64_t> irqs{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < nthreads; ++t) {
        pool.emplace_back([&, t] {
            van_cpu* c = cpus[size_t(t)];
            for (;;) {
                van_exit ex{};
                const uint32_t k = van_run(c, &st[size_t(t)], 0, &ex);
                if (k == VAN_EXIT_SYSCALL) break;
                if (k == VAN_EXIT_IRQ) {
                    van_cpu_clear(c, VAN_PENDING_KICK);
                    irqs.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                std::fprintf(stderr, "vCPU %d: exit %u at pc %" PRIx64 " insn %08x\n", t, k, ex.pc, ex.insn);
                failed.fetch_add(1);
                break;
            }
            finished.fetch_add(1);
        });
    }
    // Host-side invalidation and interrupts while the vCPUs run; bounded.
    const uint8_t* host_a = mem.pages.at(kPageA).first;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    uint64_t rnd = 0x9e3779b97f4a7c15ull;
    bool timed_out = false;
    while (finished.load() < nthreads) {
        if (std::chrono::steady_clock::now() > deadline) {
            timed_out = true;
            for (van_cpu* c : cpus) van_cpu_post(c, VAN_PENDING_STOP);
            break;
        }
        rnd ^= rnd << 13;
        rnd ^= rnd >> 7;
        rnd ^= rnd << 17;
        van_engine_invalidate_code(e, host_a, 4096);
        if (rnd % 4 == 0) van_cpu_post(cpus[rnd % size_t(nthreads)], VAN_PENDING_KICK);
        std::this_thread::sleep_for(std::chrono::microseconds(20 + rnd % 100));
    }
    for (auto& th : pool) th.join();

    int bad = 0;
    auto expect = [&](int t, const char* what, uint64_t got, uint64_t want) {
        if (got != want) {
            std::fprintf(stderr, "vCPU %d: %s %" PRIu64 ", expected %" PRIu64 "\n", t, what, got, want);
            ++bad;
        }
    };
    const uint64_t last = st[size_t(wr)].x[10];
    uint64_t decreases = 0;
    expect(wr, "writer versions", last, versions);
    for (int t = 0; t < observers && !timed_out && !failed; ++t) {
        const van_cpu_state& s = st[size_t(t)];
        expect(t, "loop count", s.x[2], iters);
        if (t < runners) {
            expect(t, "callee count", s.x[3], iters);
            expect(t, "versions older than the newest run minus one", s.x[7], 0);
            if (s.x[6] > last) expect(t, "version beyond the last one", s.x[6], last);
            decreases += s.x[8];
        } else {
            expect(t, "versions older than the one published before the ISB", s.x[7], 0);
        }
    }
    // After the writer finished, every vCPU runs the last version.
    for (int t = 0; t < observers && !timed_out && !failed; ++t) {
        van_cpu_state& s = st[size_t(t)];
        s.x[9] = 1;
        s.pc = t < runners ? kPageA : kSync;
        van_cpu_clear(cpus[size_t(t)], VAN_PENDING_KICK);  // a late interrupt
        van_exit ex{};
        expect(t, "exit of the last call", van_run(cpus[size_t(t)], &s, 0, &ex), VAN_EXIT_SYSCALL);
        expect(t, "version after the writer finished", s.x[0], last);
    }
    van_stats total{};
    for (van_cpu* c : cpus) {
        van_stats s;
        van_cpu_get_stats(c, &s);
        total.blocks_translated += s.blocks_translated;
        total.blocks_invalidated += s.blocks_invalidated;
    }
    std::printf("%d runners + %d synchronized x %" PRIu64 " iterations%s, %" PRIu64 " versions, %" PRIu64
                " interrupts, %" PRIu64 " blocks translated, %" PRIu64
                " calls ran an older version than the call before (allowed): %s\n",
                runners, sync_runners, iters, use_jitter ? " (jitter)" : "", versions, irqs.load(),
                total.blocks_translated, decreases,
                (bad || failed || timed_out) ? "FAILED" : "all counts exact");
    if (timed_out) std::fprintf(stderr, "timed out after %d s\n", seconds);
#if defined(VAN_ENGINE_TEST_HOOKS)
    van::test_hook.store(nullptr, std::memory_order_release);
#endif
    van_engine_destroy(e);
    for (uint8_t* p : owned) std::free(p);
    return (bad || failed || timed_out) ? 1 : 0;
}
