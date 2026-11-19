// SPDX-License-Identifier: GPL-2.0-or-later
//
// Multi-threaded stress test for code invalidation while vCPUs run, in the
// pattern of ART's JIT: in one address space,
//   - runner vCPUs loop over chained blocks, BL/RET and BLR on a code page
//     (A) and call a function on a writable code page (C);
//   - a writer vCPU keeps rewriting that function to `movz x0, #k; ret`
//     with increasing k and publishes each version with DC CVAU, DSB, IC IVAU,
//     DSB, ISB;
//   - an invalidator vCPU loops on IC IVAU of A and C;
//   - a host thread calls van_engine_invalidate_code() on A and posts
//     interrupts at random.
// Every runner must count its iterations exactly, see the function's value
// never decrease, and see the last version once the writer is done.
//
//   engine_code_stress [--runners R] [--iters N] [--seconds S]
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

using namespace a64;

namespace {

constexpr uint64_t kPageA = 0x400000;   // runner loop and its callee
constexpr uint64_t kPageB = 0x401000;   // invalidator loop
constexpr uint64_t kPageC = 0x402000;   // the rewritten function (RWX)
constexpr uint64_t kPageW = 0x403000;   // writer loop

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
// x3 (callee on page A); x6 the last value seen, x7 decreases seen.
std::vector<uint32_t> runner() {
    return {
        /* 0 L:  */ addi(2, 2, 1),
        /* 1     */ b(1),
        /* 2 M:  */ blr(5),
        /* 3     */ cmpr(0, 6),
        /* 4     */ bcond(2, 2),             // b.hs OK
        /* 5     */ addi(7, 7, 1),
        /* 6 OK: */ mov(6, 0),
        /* 7     */ bl(5),                   // F
        /* 8     */ subsi(9, 9, 1),
        /* 9     */ bcond(1, -9),            // b.ne L
        /* 10    */ svc(0),
        /* 11    */ nop(),
        /* 12 F: */ addi(3, 3, 1),
        /* 13    */ ret(),
    };
}

// Invalidator: x9 iterations of IC IVAU on x1 (page A) and x4 (page C).
std::vector<uint32_t> invalidator() {
    return {ic_ivau(1), ic_ivau(4), subsi(9, 9, 1), bcond(1, -3), svc(0)};
}

// Writer: x9 versions; x13 = &function, x12 = MOVZ X0 opcode, x10 = k.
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
        /* 8    */ subsi(9, 9, 1),
        /* 9    */ bcond(1, -9),             // b.ne L
        /* 10   */ svc(0),
    };
}

}  // namespace

int main(int argc, char** argv) {
    int runners = 4;
    uint64_t iters = 200000;
    int seconds = 60;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--runners") && i + 1 < argc) runners = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--iters") && i + 1 < argc) iters = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atoi(argv[++i]);
        else {
            std::fprintf(stderr, "usage: %s [--runners R] [--iters N] [--seconds S]\n", argv[0]);
            return 2;
        }
    }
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
    put(page(kPageA, rx), runner());
    put(page(kPageB, rx), invalidator());
    uint8_t* fn = page(kPageC, rx | VAN_PROT_WRITE);
    put(fn, {movz(0, 0), ret()});
    put(page(kPageW, rx), writer());

    van_engine_config cfg{};
    cfg.max_block_insns = 4;  // more blocks, links and transitions
    van_engine* e = van_engine_create(&cfg);
    const van_mmu_ops ops{&Mem::translate};
    van_aspace* as = van_aspace_create(e, &ops, &mem);
    const int nthreads = runners + 2;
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
        } else if (t == runners) {
            s.pc = kPageB;
            s.x[9] = iters;
            s.x[1] = kPageA;
            s.x[4] = kPageC;
        } else {
            s.pc = kPageW;
            s.x[9] = versions;
            s.x[12] = movz(0, 0);
            s.x[13] = kPageC;
        }
    }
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
            std::fprintf(stderr, "runner %d: %s %" PRIu64 ", expected %" PRIu64 "\n", t, what, got, want);
            ++bad;
        }
    };
    const uint64_t last = st[size_t(runners + 1)].x[10];
    expect(-1, "writer versions", last, versions);
    for (int t = 0; t < runners && !timed_out && !failed; ++t) {
        const van_cpu_state& s = st[size_t(t)];
        expect(t, "loop count", s.x[2], iters);
        expect(t, "callee count", s.x[3], iters);
        expect(t, "decreasing values seen", s.x[7], 0);
        if (s.x[6] > last) expect(t, "value beyond the last version", s.x[6], last);
    }
    // After the writer finished, every vCPU sees the last version.
    for (int t = 0; t < runners && !timed_out && !failed; ++t) {
        van_cpu_state& s = st[size_t(t)];
        s.x[9] = 1;
        s.pc = kPageA;
        van_cpu_clear(cpus[size_t(t)], VAN_PENDING_KICK);  // a late interrupt
        van_exit ex{};
        expect(t, "exit of the last call", van_run(cpus[size_t(t)], &s, 0, &ex), VAN_EXIT_SYSCALL);
        expect(t, "value after the writer finished", s.x[0], last);
    }
    van_stats total{};
    for (van_cpu* c : cpus) {
        van_stats s;
        van_cpu_get_stats(c, &s);
        total.blocks_translated += s.blocks_translated;
        total.blocks_invalidated += s.blocks_invalidated;
    }
    std::printf("%d runners x %" PRIu64 " iterations, %" PRIu64 " versions, %" PRIu64
                " interrupts, %" PRIu64 " blocks translated: %s\n",
                runners, iters, versions, irqs.load(), total.blocks_translated,
                (bad || failed || timed_out) ? "FAILED" : "all counts exact");
    if (timed_out) std::fprintf(stderr, "timed out after %d s\n", seconds);
    van_engine_destroy(e);
    for (uint8_t* p : owned) std::free(p);
    return (bad || failed || timed_out) ? 1 : 0;
}
