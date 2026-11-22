// SPDX-License-Identifier: GPL-2.0-or-later
//
// Address spaces destroyed while vCPUs run others, as the kernel host does
// (runtime/src/kernel_host.cpp, engine_aspace_destroy()): vCPU threads run
// the processes of a pool of address spaces, all sharing one code page
// (translations are copied between the spaces) with a data page each, and
// now and then wait idle with the last space still selected. Now and then
// a process ends; its address space is destroyed once its last reference
// is gone, by the vCPU thread that dropped it (at once, as the host does)
// or by the main thread (which takes ended processes from the pool and
// leaves the pool alone for a while after destroying them), while other
// vCPUs may still have it selected (the destroy deselects it on them) and
// select or run other spaces meanwhile. As in the host, a vCPU calls
// van_cpu_set_aspace() only when the space differs from the one it
// selected last (its selection word, which the destroying thread clears
// with a compare-and-swap first), and sometimes drops its TLBs
// (van_cpu_flush_tlb()) between runs. A small translation budget makes
// translating vCPUs drop other spaces' translations as well.
// Oracles: every run ends at its SVC after its iterations, with its calls
// counted, and the vCPU's data word in the process (one per vCPU) holds
// exactly what the vCPU added; at least 100 spaces were destroyed, at least
// 10 of them while another vCPU had them selected; under ThreadSanitizer,
// no report (a vCPU's state that a destroy on another thread deselects is
// read and written under the engine's mutex, or atomically).
//
//   engine_aspace_churn [--vcpus N] [--spaces K] [--runs R] [--seconds S] [--cache BYTES]
// R runs per vCPU thread, ending earlier after S seconds.
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "a64_asm.h"
#include "van/engine.h"

using namespace a64;

namespace {

constexpr uint64_t kCode = 0x400000;
constexpr uint64_t kFn = kCode + 7 * 4;
constexpr uint64_t kData = 0x500000;
constexpr int kMaxVcpus = 32;
constexpr size_t kReuseAfter = 64;  // retired data pages kept before reuse

// x9 iterations of: the vCPU's word ([x12]) += x1; BLR to F (x5), which
// counts in x2; then SVC
std::vector<uint32_t> program() {
    return {
        /* 0 L: */ ldr_u(3, 3, 12, 0),
        /* 1    */ addr(3, 3, 1),
        /* 2    */ str_u(3, 3, 12, 0),
        /* 3    */ blr(5),
        /* 4    */ subsi(9, 9, 1),
        /* 5    */ bcond(NE, -5),
        /* 6    */ svc(0),
        /* 7 F: */ addi(2, 2, 1),
        /* 8    */ ret(),
    };
}

uint8_t* g_code = nullptr;  // read-only once the threads run

struct Proc {
    van_aspace* as = nullptr;
    uint8_t* data = nullptr;
    uint64_t token = 0;
    int refs = 0;        // pool lock
    bool ended = false;  // pool lock
    uint64_t expect[kMaxVcpus] = {};  // vCPU i's word, by vCPU i while it holds a reference
};

int translate(void* ctx, uint64_t va, uint32_t, van_page* out) {
    auto* p = static_cast<Proc*>(ctx);
    if (va == kCode) {
        out->host = g_code;
        out->prot = VAN_PROT_READ | VAN_PROT_EXEC;
        return 0;
    }
    if (va == kData) {
        out->host = p->data;
        out->prot = VAN_PROT_READ | VAN_PROT_WRITE;
        return 0;
    }
    return -1;
}

const van_mmu_ops kOps{&translate};

struct World {
    van_engine* e = nullptr;
    std::vector<van_cpu*> cpus;
    std::vector<std::atomic<van_aspace*>> selected;  // the host's selection words
    std::mutex pool;
    std::vector<Proc*> live;          // pool lock
    std::deque<uint8_t*> retired;     // pool lock
    std::vector<Proc*> doomed;        // pool lock: ended, unreferenced, for the main thread
    std::vector<uint8_t*> pages;      // every data page (freed at the end)
    uint64_t next_token = 1;          // pool lock
    std::atomic<uint64_t> destroyed{0}, deselected{0}, runs{0}, bad{0};

    explicit World(size_t n) : selected(n) {}

    // A new process (pool lock held)
    Proc* spawn() {
        auto* p = new Proc;
        if (retired.size() > kReuseAfter) {
            p->data = retired.front();
            retired.pop_front();
        } else {
            p->data = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
            pages.push_back(p->data);
        }
        std::memset(p->data, 0, 4096);
        p->token = next_token++;
        p->as = van_aspace_create(e, &kOps, p);
        if (!p->as) std::abort();
        return p;
    }

    // The last reference of an ended process gone: forgotten where it was
    // selected last, then destroyed (no vCPU runs it, some may still have
    // it selected); its data page, poisoned, for the caller to retire
    uint8_t* destroy(Proc* p, size_t self) {
        for (size_t i = 0; i < selected.size(); ++i) {
            van_aspace* expected = p->as;
            if (selected[i].compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel) && i != self)
                deselected.fetch_add(1, std::memory_order_relaxed);
        }
        van_aspace_destroy(p->as);
        destroyed.fetch_add(1, std::memory_order_relaxed);
        uint8_t* data = p->data;
        std::memset(data, 0xa5, 4096);  // a stale access reads this
        delete p;
        return data;
    }
};

uint64_t next(uint64_t& r) {
    r ^= r << 13;
    r ^= r >> 7;
    r ^= r << 17;
    return r;
}

void vcpu_thread(World& w, size_t i, uint64_t runs, std::chrono::steady_clock::time_point deadline) {
    van_cpu* c = w.cpus[i];
    uint64_t r = 0x9e3779b97f4a7c15ull * (i + 1);
    for (uint64_t n = 0; n < runs; ++n) {
        if ((n & 63) == 0 && std::chrono::steady_clock::now() >= deadline) break;
        Proc* p;
        size_t slot;
        {
            std::lock_guard<std::mutex> lock(w.pool);
            slot = next(r) % w.live.size();
            p = w.live[slot];
            p->refs++;
        }
        if (w.selected[i].load(std::memory_order_relaxed) != p->as) {
            w.selected[i].store(p->as, std::memory_order_relaxed);
            van_cpu_set_aspace(c, p->as);
        }
        if (next(r) % 64 == 0) van_cpu_flush_tlb(c);
        const uint64_t iters = 1 + next(r) % 24;
        van_cpu_state st;
        van_cpu_state_init(&st);
        st.pc = kCode;
        st.x[9] = iters;
        st.x[1] = p->token;
        st.x[12] = kData + 8 * i;
        st.x[5] = kFn;
        van_exit ex{};
        const uint32_t k = van_run(c, &st, 0, &ex);
        uint64_t word;
        std::memcpy(&word, p->data + 8 * i, 8);
        const uint64_t want = p->expect[i] + iters * p->token;
        if (k != VAN_EXIT_SYSCALL || st.x[2] != iters || word != want) {
            if (w.bad.fetch_add(1) < 8)
                std::fprintf(stderr,
                             "vCPU %zu: exit %u at pc %" PRIx64 ", %" PRIu64 " of %" PRIu64 " calls, word %" PRIx64
                             " for %" PRIx64 "\n",
                             i, k, ex.pc, st.x[2], iters, word, want);
        }
        p->expect[i] = word;
        w.runs.fetch_add(1, std::memory_order_relaxed);
        bool last;
        {
            std::lock_guard<std::mutex> lock(w.pool);
            if (next(r) % 8 == 0 && !p->ended) {
                p->ended = true;
                w.live[slot] = w.spawn();
            }
            last = --p->refs == 0 && p->ended;
            if (last && next(r) % 2) {
                w.doomed.push_back(p);
                last = false;
            }
        }
        if (last) {
            uint8_t* data = w.destroy(p, i);
            std::lock_guard<std::mutex> lock(w.pool);
            w.retired.push_back(data);
        }
        // idle, with the space still selected
        if (next(r) % 8 == 0) std::this_thread::sleep_for(std::chrono::microseconds(20 + next(r) % 200));
    }
}

// The main thread's part: destroys the processes the vCPUs left to it,
// then stays away from the pool for a while (no ordering through it with
// the vCPUs that had them selected); until the vCPU threads are done
void reaper(World& w, const std::atomic<size_t>& done, size_t vcpus) {
    uint64_t r = 0x2545F4914F6CDD1Dull;
    std::vector<uint8_t*> pages;
    for (bool last = false; !last;) {
        last = done.load(std::memory_order_acquire) == vcpus;
        std::vector<Proc*> take;
        {
            std::lock_guard<std::mutex> lock(w.pool);
            for (uint8_t* d : pages) w.retired.push_back(d);
            take.swap(w.doomed);
        }
        pages.clear();
        for (Proc* p : take) pages.push_back(w.destroy(p, SIZE_MAX));
        std::this_thread::sleep_for(std::chrono::microseconds(50 + next(r) % 300));
    }
    std::lock_guard<std::mutex> lock(w.pool);
    for (uint8_t* d : pages) w.retired.push_back(d);
}

}  // namespace

int main(int argc, char** argv) {
    size_t vcpus = 4, spaces = 6, cache = 0;
    uint64_t runs = 20000;
    int seconds = 60;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--vcpus") && i + 1 < argc) vcpus = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--spaces") && i + 1 < argc) spaces = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--runs") && i + 1 < argc) runs = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--seconds") && i + 1 < argc) seconds = std::atoi(argv[++i]);
        else if (!std::strcmp(argv[i], "--cache") && i + 1 < argc) cache = std::strtoull(argv[++i], nullptr, 0);
        else {
            std::fprintf(stderr,
                         "usage: %s [--vcpus N] [--spaces K] [--runs R] [--seconds S] [--cache BYTES]\n", argv[0]);
            return 2;
        }
    }
    if (vcpus < 2 || vcpus > size_t(kMaxVcpus) || spaces < 1 || runs == 0 || seconds <= 0) {
        std::fprintf(stderr, "%s: bad counts\n", argv[0]);
        return 2;
    }
    g_code = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096));
    std::memset(g_code, 0, 4096);
    const std::vector<uint32_t> code = program();
    std::memcpy(g_code, code.data(), code.size() * 4);

    World w(vcpus);
    van_engine_config cfg{};
    cfg.max_block_insns = 4;  // more blocks and links
    cfg.cache_bytes = cache;
    w.e = van_engine_create(&cfg);
    if (!w.e) return 1;
    for (size_t i = 0; i < vcpus; ++i) w.cpus.push_back(van_cpu_create(w.e));
    {
        std::lock_guard<std::mutex> lock(w.pool);
        for (size_t k = 0; k < spaces; ++k) w.live.push_back(w.spawn());
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    std::atomic<size_t> done{0};
    std::vector<std::thread> pool;
    for (size_t i = 0; i < vcpus; ++i)
        pool.emplace_back([&, i] {
            vcpu_thread(w, i, runs, deadline);
            done.fetch_add(1, std::memory_order_release);
        });
    reaper(w, done, vcpus);
    for (auto& t : pool) t.join();

    uint64_t evictions = 0, cloned = 0;
    for (van_cpu* c : w.cpus) {
        van_stats s;
        van_cpu_get_stats(c, &s);
        evictions += s.cache_evictions;
        cloned += s.blocks_cloned;
    }
    const uint64_t destroyed = w.destroyed.load(), deselected = w.deselected.load(), bad = w.bad.load();
    const bool enough = destroyed >= 100 && deselected >= 10;
    std::printf("%zu vCPUs, %zu spaces: %" PRIu64 " runs, %" PRIu64 " spaces destroyed (%" PRIu64
                " deselected on another vCPU), %" PRIu64 " evictions, %" PRIu64 " blocks cloned, %" PRIu64
                " bad runs: %s\n",
                vcpus, spaces, w.runs.load(), destroyed, deselected, evictions, cloned, bad,
                bad ? "FAILED" : enough ? "ok" : "FAILED (too little churn)");
    for (Proc* p : w.live) {
        van_aspace_destroy(p->as);
        delete p;
    }
    for (van_cpu* c : w.cpus) van_cpu_destroy(c);
    van_engine_destroy(w.e);
    for (uint8_t* p : w.pages) std::free(p);
    std::free(g_code);
    return bad || !enough ? 1 : 0;
}
