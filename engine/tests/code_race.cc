// SPDX-License-Identifier: GPL-2.0-or-later
//
// Deterministic orderings of translation and code invalidation on vCPUs of
// one address space, forced through the engine's test-only interleaving
// points (van_engine_hooked). engine-code-stress samples these races at
// random; each case here pins one ordering and checks it against the
// architecture's rules for cross-modifying code (Arm ARM B2.2.5 and the
// instruction-fetch model of Simner et al., "ARMv8-A system semantics:
// instruction fetch in relaxed architectures", ESOP 2020):
//   - fetches of one location are not coherent with each other (test CoFF):
//     a vCPU that ran version 2 may run version 1 again until the IC IVAU
//     that follows the store of version 2 has completed;
//   - a fetch ordered after a completed IC IVAU (here: by a van_run entered
//     after it returned, or by a flag written after the writer's DSB, read
//     with a control dependency into an ISB, then reached through a patched
//     link or the indirect table) sees the store it invalidated for, or a
//     newer one (SM+cachesync-isb, MP.RF+cachesync+ctrl-isb);
//   - a vCPU that ran a version stored after a completed IC IVAU never runs
//     code older than the store that IC IVAU completed (MP.FF+cachesync+fpo).
// Three kinds of checks in the cases, kept apart:
//   CHECK_EQ, ALLOWED the architecture's rules: hold for any correct engine
//                     (ALLOWED lists every outcome they permit);
//   REACHED           the interleaving the case is about happened (what the
//                     paused vCPU read, which translation ran); the case
//                     means nothing otherwise;
//   ENGINE            where the architecture allows several outcomes, the one
//                     this engine produces (a translation reads the code when
//                     it is made; a raced translation runs once and is not
//                     cached; a published translation wins over a vCPU's
//                     own). An engine with stronger fetch would change these,
//                     and only these.
// The last cases pin the two orderings that keep the dispatcher's lookup
// without the engine mutex memory-safe (engine/README.md, Reclamation): a
// block killed between the lookup and the vCPU's quiescent point, and a
// block table replaced while a vCPU probes it.
#include <atomic>
#include <chrono>
#include <cinttypes>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

#include "a64_asm.h"
#include "check.h"
#include "internal.h"
#include "van/engine.h"

using namespace a64;
using van::TestPoint;

namespace {

constexpr uint64_t kPageA = 0x400000;  // callers
constexpr uint64_t kPageB = 0x401000;  // svc 0 in every word: one-instruction blocks to publish
constexpr uint64_t kPageC = 0x402000;  // f: movz x0, #version; ret (RWX)
constexpr uint64_t kPageW = 0x403000;  // writer: store, cache maintenance, flag
constexpr uint64_t kPageI = 0x404000;  // another vCPU's IC IVAU of page C
constexpr uint64_t kPageD = 0x405000;  // data: flag, progress word
constexpr uint64_t kCall = kPageA;           // blr x5; svc 0
constexpr uint64_t kSyncBl = kPageA + 0x100;  // flag, ISB, bl f loop
constexpr uint64_t kSyncBlr = kPageA + 0x200; // flag, ISB, blr x5 loop
constexpr uint64_t kStore = kPageW;          // str w11, [x13]; svc 0
constexpr uint64_t kCacheSync = kPageW + 0x100;
constexpr uint64_t kPublish = kPageW + 0x200;
constexpr auto kWait = std::chrono::seconds(10);

[[noreturn]] void stop_now(const char* what) {
    std::fprintf(stderr, "code_race: %s\n", what);
    std::fflush(stderr);
    std::_Exit(1);  // threads may be parked in hooks: no orderly teardown
}
[[noreturn]] void give_up(const char* what) {
    std::fprintf(stderr, "code_race: bounded wait expired: ");
    stop_now(what);
}

void expect(const char* file, int line, const char* kind, const char* what, uint64_t got,
            uint64_t want) {
    ++check::checks();
    if (got == want) return;
    std::fprintf(stderr, "%s:%d: %s: %s is %" PRIu64 ", expected %" PRIu64 "\n", file, line, kind,
                 what, got, want);
    ++check::failures();
}

void allowed(const char* file, int line, const char* what, uint64_t got,
             std::initializer_list<uint64_t> set) {
    ++check::checks();
    for (uint64_t v : set)
        if (got == v) return;
    std::fprintf(stderr, "%s:%d: architecture: %s is %" PRIu64 ", not an allowed outcome\n", file,
                 line, what, got);
    ++check::failures();
}

#define REACHED(v, want) expect(__FILE__, __LINE__, "interleaving not reached", #v, (v), (want))
#define ENGINE(v, want) \
    expect(__FILE__, __LINE__, "engine outcome (the architecture allows others)", #v, (v), (want))
#define ALLOWED(v, ...) allowed(__FILE__, __LINE__, #v, (v), {__VA_ARGS__})

// ---- pauses at the interleaving points -----------------------------------------

struct Pause {
    van_cpu* cpu = nullptr;
    TestPoint point{};
    uint64_t page = 0;
    bool armed = false, arrived = false, released = false;
};

std::mutex g_mu;
std::condition_variable g_cv;
Pause g_pause[2];

void hook(TestPoint p, van_cpu* c, uint64_t va) {
    std::unique_lock<std::mutex> lk(g_mu);
    for (Pause& x : g_pause) {
        if (!x.armed || x.cpu != c || x.point != p || (va & ~0xfffull) != x.page) continue;
        x.armed = false;
        x.arrived = true;
        g_cv.notify_all();
        if (!g_cv.wait_for(lk, kWait, [&] { return x.released; })) give_up("pause never released");
        return;
    }
}

void arm(int slot, van_cpu* c, TestPoint p, uint64_t page) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_pause[slot] = Pause{c, p, page, true, false, false};
}
void wait_arrived(int slot) {
    std::unique_lock<std::mutex> lk(g_mu);
    if (!g_cv.wait_for(lk, kWait, [&] { return g_pause[slot].arrived; }))
        give_up("vCPU never reached its pause");
}
void release(int slot) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_pause[slot].released = true;
    g_cv.notify_all();
}

// ---- the address space ------------------------------------------------------------

struct Rig {
    std::map<uint64_t, std::pair<uint8_t*, uint32_t>> pages;  // read-only once built
    van_engine* e = nullptr;
    van_aspace* as = nullptr;
    van_cpu* r = nullptr;   // runners
    van_cpu* r2 = nullptr;
    van_cpu* w = nullptr;   // writer
    van_cpu* inv = nullptr; // invalidator
    van_cpu_state st_r{}, st_r2{}, st_w{}, st_inv{};

    static int translate(void* ctx, uint64_t va, uint32_t, van_page* out) {
        auto* g = static_cast<Rig*>(ctx);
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
    static void put(uint8_t* page, uint64_t off, const std::vector<uint32_t>& w) {
        std::memcpy(page + off, w.data(), w.size() * 4);
    }

    Rig() {
        const uint32_t rx = VAN_PROT_READ | VAN_PROT_EXEC;
        uint8_t* a = map(kPageA, rx);
        put(a, kCall - kPageA, {blr(5), svc(0)});
        // Loop: read the flag [x14] into x11, ISB behind a control dependency
        // on it, call f (direct BL or BLR through the table), x6 = its
        // version, count iterations in [x15]; leave after an iteration that
        // read a nonzero flag.
        for (uint64_t at : {kSyncBl, kSyncBlr}) {
            const uint32_t call =
                at == kSyncBl ? bl(int32_t((kPageC - (at + 12)) / 4)) : blr(5);
            put(a, at - kPageA,
                {ldr_u(3, 11, 14, 0), cbz(11, 1), isb(), call, mov(6, 0), addi(16, 16, 1),
                 str_u(3, 16, 15, 0), cbz(11, -7), svc(0)});
        }
        put(map(kPageB, rx), 0, std::vector<uint32_t>(VAN_GUEST_PAGE_SIZE / 4, svc(0)));
        put(map(kPageC, rx | VAN_PROT_WRITE), 0, {movz(0, 1), ret()});
        uint8_t* w8 = map(kPageW, rx);
        put(w8, kStore - kPageW, {str_u(2, 11, 13, 0), svc(0)});
        put(w8, kCacheSync - kPageW,
            {0xD50B7B2Du /* dc cvau, x13 */, 0xD5033B9Fu /* dsb ish */, ic_ivau(13),
             0xD5033B9Fu /* dsb ish */, isb(), svc(0)});
        put(w8, kPublish - kPageW, {str_u(3, 10, 14, 0), svc(0)});
        put(map(kPageI, rx), 0, {ic_ivau(4), svc(0)});
        map(kPageD, VAN_PROT_READ | VAN_PROT_WRITE);

        e = van_engine_create(nullptr);
        const van_mmu_ops ops{&Rig::translate};
        as = van_aspace_create(e, &ops, this);
        for (van_cpu** c : {&r, &r2, &w, &inv}) {
            *c = van_cpu_create(e);
            van_cpu_set_aspace(*c, as);
        }
        for (van_cpu_state* s : {&st_r, &st_r2, &st_w, &st_inv}) {
            van_cpu_state_init(s);
            s->x[5] = kPageC;
            s->x[4] = kPageC;
            s->x[13] = kPageC;
            s->x[14] = kPageD;
            s->x[15] = kPageD + 8;
        }
        {
            std::lock_guard<std::mutex> lk(g_mu);
            for (Pause& x : g_pause) x = Pause{};
        }
        van::test_hook.store(&hook, std::memory_order_release);
    }
    ~Rig() {
        van::test_hook.store(nullptr, std::memory_order_release);
        van_engine_destroy(e);
        for (auto& [va, p] : pages) std::free(p.first);
    }
    Rig(const Rig&) = delete;
    Rig& operator=(const Rig&) = delete;

    uint32_t run(van_cpu* c, van_cpu_state& s, uint64_t pc) {
        s.pc = pc;
        van_exit ex{};
        return van_run(c, &s, 0, &ex);
    }
    // One call of f on a runner: returns the version it ran (0 on a bad exit).
    uint64_t call(van_cpu* c, van_cpu_state& s) {
        if (run(c, s, kCall) != VAN_EXIT_SYSCALL) return 0;
        return s.x[0];
    }
    // The writer stores version v of f (no cache maintenance).
    void store(uint32_t v) {
        st_w.x[11] = movz(0, v);
        CHECK_EQ(run(w, st_w, kStore), VAN_EXIT_SYSCALL);
    }
    // DC CVAU; DSB ISH; IC IVAU; DSB ISH; ISB on page C. Returns when the
    // IC IVAU has completed.
    void cache_sync() { CHECK_EQ(run(w, st_w, kCacheSync), VAN_EXIT_SYSCALL); }
    // The writer's flag store after its cache maintenance.
    void publish(uint64_t v) {
        st_w.x[10] = v;
        CHECK_EQ(run(w, st_w, kPublish), VAN_EXIT_SYSCALL);
    }
    // Another vCPU's IC IVAU of page C (say, for another function on the
    // page): f's code is unchanged.
    void unrelated_invalidation() { CHECK_EQ(run(inv, st_inv, kPageI), VAN_EXIT_SYSCALL); }
    uint64_t data(uint64_t off) {
        return __atomic_load_n(reinterpret_cast<uint64_t*>(pages.at(kPageD).first + off),
                               __ATOMIC_ACQUIRE);
    }
};

}  // namespace

// The field failure of engine-code-stress, made deterministic. R's
// translation of f raced with an unrelated invalidation of the page and ran
// once without being cached; R2's translation read the code before the
// writer's store and was published. R ran version 2 and then version 1:
// CoFF, allowed until the writer's IC IVAU completes, after which both run 2.
TEST(coff_after_a_raced_translation) {
    Rig g;
    arm(0, g.r, TestPoint::kCodeGenRead, kPageC);
    uint64_t r_first = 0, r2_first = 0;
    std::thread t1([&] { r_first = g.call(g.r, g.st_r); });
    wait_arrived(0);  // R has read the page's code generation, not the code
    g.unrelated_invalidation();
    arm(1, g.r2, TestPoint::kTranslated, kPageC);
    std::thread t2([&] { r2_first = g.call(g.r2, g.st_r2); });
    wait_arrived(1);  // R2 has read version 1
    g.store(2);
    release(0);
    t1.join();
    REACHED(r_first, 2);   // read after the store; not cached (raced)
    release(1);
    t2.join();
    REACHED(r2_first, 1);  // read before the store; cached
    const uint64_t r_again = g.call(g.r, g.st_r);
    ALLOWED(r_again, 1, 2);  // the writer's IC IVAU has not run: 1 after 2 is CoFF
    ENGINE(r_again, 1);      // R2's cached translation: the field failure
    g.cache_sync();
    CHECK_EQ(g.call(g.r, g.st_r), 2);  // ordered after the completed IC IVAU
    CHECK_EQ(g.call(g.r2, g.st_r2), 2);
}

// R ran version 3, stored after the IC IVAU that completed version 2: it may
// never run version 1 again, although R2's translation of version 1, read
// before that IC IVAU, completes after it (and runs once, uncached).
TEST(never_older_than_a_completed_invalidation) {
    Rig g;
    arm(0, g.r, TestPoint::kCodeGenRead, kPageC);
    uint64_t r_first = 0, r2_first = 0;
    std::thread t1([&] { r_first = g.call(g.r, g.st_r); });
    wait_arrived(0);
    g.unrelated_invalidation();
    arm(1, g.r2, TestPoint::kTranslated, kPageC);
    std::thread t2([&] { r2_first = g.call(g.r2, g.st_r2); });
    wait_arrived(1);  // R2 has read version 1
    g.store(2);
    g.cache_sync();
    g.store(3);
    release(0);
    t1.join();
    REACHED(r_first, 3);
    release(1);
    t2.join();
    REACHED(r2_first, 1);  // its fetch preceded the IC IVAU: runs once, not cached
    // R ran 3, stored after the IC IVAU that completed 2: never 1 again
    // (MP.FF+cachesync+fpo). No IC IVAU followed the store of 3.
    const uint64_t r_next = g.call(g.r, g.st_r);
    ALLOWED(r_next, 2, 3);
    ENGINE(r_next, 3);  // R2's translation of 1 was not cached; R translates anew
    // R2 enters after the IC IVAU that completed 2.
    const uint64_t r2_next = g.call(g.r2, g.st_r2);
    ALLOWED(r2_next, 2, 3);
    ENGINE(r2_next, 3);  // R's cached translation
}

// A van_run entered after the IC IVAU returned runs the new version while
// another vCPU still holds a translation of the old one; that translation
// is dropped in favour of the cached new one.
TEST(entry_after_a_completed_invalidation) {
    Rig g;
    arm(1, g.r2, TestPoint::kTranslated, kPageC);
    uint64_t r2_first = 0;
    std::thread t2([&] { r2_first = g.call(g.r2, g.st_r2); });
    wait_arrived(1);  // R2 has read version 1
    g.store(2);
    g.cache_sync();
    CHECK_EQ(g.call(g.r, g.st_r), 2);  // entered after the completed IC IVAU
    release(1);
    t2.join();
    ALLOWED(r2_first, 1, 2);  // R2 entered van_run before the IC IVAU completed
    ENGINE(r2_first, 2);      // the published translation wins over R2's own
    CHECK_EQ(g.call(g.r2, g.st_r2), 2);
}

// A translation made before an IC IVAU of its page completed runs once and
// is never cached: the next entry runs the new version.
TEST(raced_translation_is_not_cached) {
    Rig g;
    arm(1, g.r2, TestPoint::kTranslated, kPageC);
    uint64_t r2_first = 0;
    std::thread t2([&] { r2_first = g.call(g.r2, g.st_r2); });
    wait_arrived(1);
    g.store(2);
    g.cache_sync();
    release(1);
    t2.join();
    REACHED(r2_first, 1);  // R2 ran its own translation, made before the store
    CHECK_EQ(g.call(g.r2, g.st_r2), 2);  // entered after the completed IC IVAU
    CHECK_EQ(g.call(g.r, g.st_r), 2);
    van_stats s;
    van_cpu_get_stats(g.r2, &s);
    ENGINE(s.blocks_translated, 4);  // A, f (raced, not cached), the return block, f again
}

// Inside one van_run: R loops calling f through a patched link (BL) or the
// indirect table (BLR), each call after reading the writer's flag and
// executing ISB behind a control dependency on it. Once the flag, stored
// after the DSB that follows the writer's IC IVAU, reads nonzero, the call
// must run the new version (MP.RF+cachesync+ctrl-isb): the kill must have
// reset the link or the table entry R would otherwise follow.
static void flag_and_isb(uint64_t loop) {
    Rig g;
    std::atomic<bool> done{false};
    uint32_t kind = 0;
    std::thread t1([&] {
        kind = g.run(g.r, g.st_r, loop);
        done.store(true, std::memory_order_release);
    });
    const auto deadline = std::chrono::steady_clock::now() + kWait;
    while (g.data(8) < 3) {  // f is cached and R's way to it resolved
        if (std::chrono::steady_clock::now() > deadline) give_up("the loop never ran");
        std::this_thread::yield();
    }
    g.store(2);
    g.cache_sync();
    g.publish(2);
    while (!done.load(std::memory_order_acquire)) {
        if (std::chrono::steady_clock::now() > deadline) {
            van_cpu_post(g.r, VAN_PENDING_STOP);
            t1.join();
            give_up("the loop never saw the flag");
        }
        std::this_thread::yield();
    }
    t1.join();
    CHECK_EQ(kind, VAN_EXIT_SYSCALL);
    REACHED(g.st_r.x[11], 2);  // the last iteration read the flag
    CHECK_EQ(g.st_r.x[6], 2);  // and then, after its ISB, ran the new version
}

TEST(flag_and_isb_then_bl) { flag_and_isb(kSyncBl); }
TEST(flag_and_isb_then_blr) { flag_and_isb(kSyncBlr); }

// ---- the lookup without the engine mutex ------------------------------------------

namespace {
van_stats stats_of(van_cpu* c) {
    van_stats s;
    van_cpu_get_stats(c, &s);
    return s;
}
}  // namespace

// R finds block A live without the mutex (which another thread holds, so R
// cannot take it) and, before R reads the retire generation, A's code is
// replaced and A killed. R checks A's self link again after that read and
// translates the new code: entering A would run a block that a free after
// R's quiescent point (R's generation already covering A's retirement)
// could release while R runs it.
TEST(block_killed_between_lookup_and_quiescent_point) {
    Rig g;
    CHECK_EQ(g.call(g.r, g.st_r), 1);  // A translated, not in the table: the next run looks it up
    const van_stats s0 = stats_of(g.r);
    arm(0, g.r, TestPoint::kFoundUnlocked, kPageA);
    g.e->mu.lock();
    uint64_t r_first = 0;
    std::thread t1([&] { r_first = g.call(g.r, g.st_r); });
    wait_arrived(0);  // R found A live, could not take the mutex, has not read the generation
    g.e->mu.unlock();
    uint8_t* page_a = g.pages.at(kPageA).first;
    Rig::put(page_a, kCall - kPageA, {movz(0, 7), svc(0)});
    van_engine_invalidate_code(g.e, page_a, VAN_GUEST_PAGE_SIZE);
    release(0);
    t1.join();
    ALLOWED(r_first, 1, 7);  // R's run began before the invalidation completed
    ENGINE(r_first, 7);      // the killed A is not entered
    const van_stats s1 = stats_of(g.r);
    ENGINE(s1.blocks_translated, s0.blocks_translated + 1);  // the new A
    ENGINE(s1.blocks_found_unlocked, s0.blocks_found_unlocked);
    CHECK_EQ(g.call(g.r, g.st_r), 7);
}

// R reads its space's block table for A and, before R probes it, W
// publishes blocks of the same space until the map grows into a new table.
// The replaced table must be retired, not freed, while R may still probe
// it: the case checks that before it lets R probe (a free it missed would
// be a use-after-free in R's probe under AddressSanitizer). R finds A in
// the replaced table and runs it.
TEST(block_table_replaced_while_a_vcpu_probes_it) {
    Rig g;
    CHECK_EQ(g.call(g.r, g.st_r), 1);  // A, f and the return block published; A not in the table
    const van::BlockTable* t0 = g.as->blocks.table_unlocked();
    arm(0, g.r, TestPoint::kBlockTableRead, kPageA);
    uint64_t r_first = 0;
    std::thread t1([&] { r_first = g.call(g.r, g.st_r); });
    wait_arrived(0);  // R has read the table t0, not probed it
    uint64_t pc = kPageB;
    while (g.as->blocks.table_unlocked() == t0 && pc < kPageB + VAN_GUEST_PAGE_SIZE) {
        CHECK_EQ(g.run(g.w, g.st_w, pc), VAN_EXIT_SYSCALL);
        pc += 4;
    }
    REACHED(uint64_t(g.as->blocks.table_unlocked() != t0), 1);  // the map grew
    bool retired = false;
    {
        std::lock_guard<van::EngineMutex> lk(g.e->mu);
        for (const auto& [gen, t] : g.e->dead_tables) retired |= t == t0;
    }
    CHECK(retired);  // kept for R, which has not passed a quiescent point since
    // R, still paused, would probe freed memory: stop before releasing it
    if (!retired) stop_now("the replaced table was freed while a vCPU may probe it");
    release(0);
    t1.join();
    CHECK_EQ(r_first, 1);
    const van_stats s = stats_of(g.r);
    ENGINE(s.blocks_translated, 3);  // A was found in t0, not translated again
    CHECK(s.blocks_found_unlocked > 0);
}

int main(int argc, char** argv) { return check::run_all(argc, argv); }
