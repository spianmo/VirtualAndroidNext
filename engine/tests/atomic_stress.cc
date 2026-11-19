// SPDX-License-Identifier: GPL-2.0-or-later
//
// Multi-threaded stress test for exclusives and atomics: several host
// threads, each running its own vCPU in one shared address space, update
// shared counters with every kind of atomic the engine offers, while the main
// thread interrupts them (VAN_PENDING_KICK) at random, so exits land in the
// middle of LL/SC sequences. Every update must be counted exactly once.
//
//   engine_atomic_stress [--threads T] [--iters N] [--seconds S]
//
// Per iteration each thread does: LDADDAL; ART's CAS loop (ldaxr/cmp/b.ne/
// stlxr/cbnz, fused by the translator); an LDXR/ADD/STXR loop; a SWPA/STLR
// spinlock around a plain load-add-store; a CASP 128-bit counter (+1 low,
// -1 high); an LDXP/STXP 2 x 32 counter.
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

constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kData = 0x10000000;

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

// A tiny assembler with labels for the guest loop.
struct Asm {
    std::vector<uint32_t> w;
    std::map<int, size_t> labels;
    struct Fix {
        size_t at;
        int label;
        int kind;  // 0 imm26, 1 imm19
    };
    std::vector<Fix> fixes;
    void put(uint32_t x) { w.push_back(x); }
    void bind(int l) { labels[l] = w.size(); }
    void br19(uint32_t base, int l) {
        fixes.push_back({w.size(), l, 1});
        put(base);
    }
    void b26(int l) {
        fixes.push_back({w.size(), l, 0});
        put(0x14000000u);
    }
    std::vector<uint32_t> done() {
        for (const Fix& f : fixes) {
            const int32_t d = int32_t(labels.at(f.label)) - int32_t(f.at);
            w[f.at] |= f.kind == 0 ? (uint32_t(d) & 0x3ffffff) : ((uint32_t(d) & 0x7ffff) << 5);
        }
        return w;
    }
};

std::vector<uint32_t> guest_loop() {
    // x0 iterations, x1 counters; x2..x17 scratch.
    Asm a;
    enum { LOOP, RETRY, CAS, FAIL, CASDONE, L3, LOCK, C5, C5DONE, L6 };
    a.bind(LOOP);
    a.put(movz(9, 1));
    a.put(lse(0, 3, 9, 10, 1, true, true));          // ldaddal x9, x10, [x1]
    a.put(addi(13, 1, 8));                           // CAS loop on [x1 + 8]
    a.put(ldr_u(3, 11, 13, 0));
    a.bind(RETRY);
    a.put(addi(12, 11, 1));
    a.bind(CAS);
    a.put(ldxr(3, 14, 13, true));
    a.put(cmpr(14, 11));
    a.br19(0x54000001u, FAIL);                       // b.ne FAIL
    a.put(stxr(3, 15, 12, 13, true));
    a.br19(0x35000000u | 15, CAS);                   // cbnz w15, CAS
    a.b26(CASDONE);
    a.bind(FAIL);
    a.put(mov(11, 14));
    a.b26(RETRY);
    a.bind(CASDONE);
    a.put(addi(13, 1, 16));                          // LDXR/ADD/STXR on [x1 + 16]
    a.bind(L3);
    a.put(ldxr(3, 14, 13));
    a.put(addi(14, 14, 1));
    a.put(stxr(3, 15, 14, 13));
    a.br19(0x35000000u | 15, L3);
    a.put(addi(13, 1, 24));                          // spinlock at [x1 + 24]
    a.put(movz(16, 1, 0, false));
    a.bind(LOCK);
    a.put(lse(8, 2, 16, 17, 13, true, false));       // swpa w16, w17, [x13]
    a.br19(0x35000000u | 17, LOCK);                  // cbnz w17, LOCK
    a.put(ldr_u(3, 14, 1, 32));
    a.put(addi(14, 14, 1));
    a.put(str_u(3, 14, 1, 32));
    a.put(stlr(2, 31, 13));                          // stlr wzr, [x13]
    a.put(addi(13, 1, 48));                          // CASP counter at [x1 + 48]
    a.put(ldp_x(2, 3, 13, 0));
    a.bind(C5);
    a.put(addi(4, 2, 1));
    a.put(subi(5, 3, 1));
    a.put(mov(6, 2));
    a.put(mov(7, 3));
    a.put(casp(true, 6, 4, 13, true, true));         // caspal x6, x7, x4, x5, [x13]
    a.put(cmpr(6, 2));
    a.put(0xFA4300E0u);                              // ccmp x7, x3, #0, eq
    a.br19(0x54000000u, C5DONE);                     // b.eq C5DONE
    a.put(mov(2, 6));
    a.put(mov(3, 7));
    a.b26(C5);
    a.bind(C5DONE);
    a.put(addi(13, 1, 64));                          // LDXP/STXP 2 x 32 at [x1 + 64]
    a.bind(L6);
    a.put(ldxp(false, 14, 15, 13, true));
    a.put(addi(14, 14, 1, false));
    a.put(addi(15, 15, 2, false));
    a.put(stxp(false, 16, 14, 15, 13, true));
    a.br19(0x35000000u | 16, L6);
    a.put(subsi(0, 0, 1));
    a.br19(0x54000001u, LOOP);                       // b.ne LOOP
    a.put(svc(0));
    return a.done();
}

}  // namespace

int main(int argc, char** argv) {
    int threads = 4;
    uint64_t iters = 20000;
    int seconds = 60;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--threads") && i + 1 < argc) threads = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--iters") && i + 1 < argc) iters = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atoi(argv[++i]);
        else {
            std::fprintf(stderr, "usage: %s [--threads T] [--iters N] [--seconds S]\n", argv[0]);
            return 2;
        }
    }
    Mem mem;
    auto* code = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    auto* data = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(code, 0, 4096);
    std::memset(data, 0, 4096);
    const auto words = guest_loop();
    std::memcpy(code, words.data(), words.size() * 4);
    mem.pages[kCode] = {code, VAN_PROT_READ | VAN_PROT_EXEC};
    mem.pages[kData] = {data, VAN_PROT_READ | VAN_PROT_WRITE};

    van_engine* e = van_engine_create(nullptr);
    const van_mmu_ops ops{&Mem::translate};
    van_aspace* as = van_aspace_create(e, &ops, &mem);
    std::vector<van_cpu*> cpus;
    for (int t = 0; t < threads; ++t) {
        cpus.push_back(van_cpu_create(e));
        van_cpu_set_aspace(cpus.back(), as);
    }
    std::atomic<int> finished{0}, failed{0};
    std::atomic<uint64_t> irqs{0};
    std::vector<std::thread> pool;
    for (int t = 0; t < threads; ++t) {
        pool.emplace_back([&, t] {
            van_cpu_state st;
            van_cpu_state_init(&st);
            st.x[0] = iters;
            st.x[1] = kData;
            st.pc = kCode;
            for (;;) {
                van_exit ex{};
                const uint32_t k = van_run(cpus[size_t(t)], &st, 0, &ex);
                if (k == VAN_EXIT_SYSCALL) break;
                if (k == VAN_EXIT_IRQ) {
                    van_cpu_clear(cpus[size_t(t)], VAN_PENDING_KICK);
                    irqs.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                std::fprintf(stderr, "thread %d: exit %u at pc %" PRIx64 " insn %08x\n", t, k, ex.pc, ex.insn);
                failed.fetch_add(1);
                break;
            }
            finished.fetch_add(1);
        });
    }
    // Interrupt the vCPUs at random while they run; bounded by --seconds.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    uint64_t rnd = 0x9e3779b97f4a7c15ull;
    bool timed_out = false;
    while (finished.load() < threads) {
        if (std::chrono::steady_clock::now() > deadline) {
            timed_out = true;
            for (van_cpu* c : cpus) van_cpu_post(c, VAN_PENDING_STOP);
            break;
        }
        rnd ^= rnd << 13;
        rnd ^= rnd >> 7;
        rnd ^= rnd << 17;
        van_cpu_post(cpus[rnd % size_t(threads)], VAN_PENDING_KICK);
        std::this_thread::sleep_for(std::chrono::microseconds(50 + rnd % 200));
    }
    for (auto& th : pool) th.join();

    uint64_t c[10];
    std::memcpy(c, data, sizeof c);
    const uint64_t n = uint64_t(threads) * iters;
    int bad = 0;
    auto expect = [&](const char* what, uint64_t got, uint64_t want) {
        if (got != want) {
            std::fprintf(stderr, "%s: %" PRIu64 ", expected %" PRIu64 "\n", what, got, want);
            ++bad;
        }
    };
    expect("LDADDAL counter", c[0], n);
    expect("CAS-loop counter", c[1], n);
    expect("LDXR/STXR counter", c[2], n);
    expect("spinlock word", c[3], 0);
    expect("spinlock-protected counter", c[4], n);
    expect("CASP low", c[6], n);
    expect("CASP high", c[7], uint64_t(0) - n);
    expect("LDXP/STXP low word", c[8] & 0xffffffffu, n & 0xffffffffu);
    expect("LDXP/STXP high word", c[8] >> 32, (2 * n) & 0xffffffffu);
    std::printf("%d threads x %" PRIu64 " iterations, %" PRIu64 " interrupts: %s\n", threads, iters,
                irqs.load(), (bad || failed || timed_out) ? "FAILED" : "all counters exact");
    if (timed_out) std::fprintf(stderr, "timed out after %d s\n", seconds);
    van_engine_destroy(e);
    std::free(code);
    std::free(data);
    return (bad || failed || timed_out) ? 1 : 0;
}
