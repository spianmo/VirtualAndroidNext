// SPDX-License-Identifier: GPL-2.0-or-later
//
// The region runtime (engine/README.md, Native units) with the hand-written
// units of rgn_units.S: every case runs the same guest code from the same
// state in an engine without units (the gadget path, the reference) and in
// one with the units registered, and compares registers, NZCV, memory and
// the exit; the statistics show which region paths ran.
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <thread>
#include <vector>

#include "check.h"
#include "guest.h"
#include "internal.h"

#if defined(__SANITIZE_THREAD__)
#define VAN_TEST_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define VAN_TEST_TSAN 1
#endif
#endif

extern "C" {
extern const uint8_t rgnu_a[], rgnu_a_end[], rgnu_b[], rgnu_b_end[], rgnu_c[], rgnu_c_end[];
extern const uint8_t rgnu_s[], rgnu_s_end[];
extern const uint64_t rgnu_a_tab[], rgnu_b_tab[], rgnu_c_tab[], rgnu_s_tab[];
}

namespace {

using namespace a64;
using van::Binding;
using van::NtEntry;
using van::RgnRec;

constexpr uint64_t kA = 0x100000, kB = 0x101000, kC = 0x102000, kS = 0x104000;
constexpr uint64_t kData = 0x200000, kStack = 0x300000, kStackTop = 0x303000;

uint32_t eor_r(uint32_t rd, uint32_t rn, uint32_t rm) { return 0xCA000000u | (rm << 16) | (rn << 5) | rd; }
uint32_t str_pre(uint32_t rt, uint32_t rn, int32_t imm) {
    return 0xF8000C00u | ((uint32_t(imm) & 0x1ff) << 12) | (rn << 5) | rt;
}
uint32_t ldr_post(uint32_t rt, uint32_t rn, int32_t imm) {
    return 0xF8400400u | ((uint32_t(imm) & 0x1ff) << 12) | (rn << 5) | rt;
}

// The guest pages the units implement (rgn_units.S has the same listings).
std::vector<uint32_t> page_a() {
    std::vector<uint32_t> w(1024, 0);
    w[0] = addi(0, 0, 1);
    w[1] = addr(1, 1, 0);
    w[2] = eor_r(2, 1, 0);
    w[3] = mrs(9, MIDR_EL1);  // not covered
    w[4] = addr(0, 0, 9);
    w[5] = svc(0);
    w[6] = ldr_u(3, 2, 3, 0);  // loop: ldr x2, [x3]
    w[7] = addr(2, 2, 1);
    w[8] = str_u(3, 2, 3, 0);
    w[9] = addi(3, 3, 8);
    w[10] = subsi(8, 8, 1);
    w[11] = bcond(NE, 6 - 11);
    w[12] = svc(0);
    w[13] = ldur(3, 2, 3, 4);
    w[14] = mov(5, 2);
    w[15] = svc(0);
    w[16] = b((0x1000 - 64) / 4);  // to B+0
    w[17] = addi(0, 0, 1);         // loop without memory
    w[18] = subsi(8, 8, 1);
    w[19] = bcond(NE, -2);
    w[20] = svc(0);
    return w;
}

std::vector<uint32_t> page_b() {
    std::vector<uint32_t> w(1024, 0);
    w[0] = addi(0, 0, 100);
    w[1] = bl(3);
    w[2] = addr(0, 0, 1);
    w[3] = svc(0);
    w[4] = addi(1, 1, 7);
    w[5] = ret();
    w[6] = bl(2);  // recursion with x9 levels
    w[7] = svc(0);
    w[8] = str_pre(30, 31, -16);
    w[9] = addi(10, 10, 1);
    w[10] = subsi(9, 9, 1);
    w[11] = bcond(EQ, 2);
    w[12] = bl(-4);
    w[13] = ldr_post(30, 31, 16);
    w[14] = ret();
    w[15] = bl((0x1000 - 60) / 4);  // to C+0
    w[16] = addi(0, 0, 1);
    w[17] = svc(0);
    w[18] = blr(11);
    w[19] = addi(0, 0, 1);
    w[20] = svc(0);
    w[21] = br(11);
    w[22] = addi(0, 0, 1);
    w[23] = svc(0);
    w[24] = addi(0, 0, 2);
    w[25] = svc(0);
    w[26] = bl(2);
    w[27] = svc(0);
    w[28] = adr(30, 8);
    w[29] = ret();
    w[30] = addi(0, 0, 5);
    w[31] = svc(0);
    return w;
}

std::vector<uint32_t> page_c() {
    std::vector<uint32_t> w(1024, 0);
    w[0] = addr(0, 0, 1);
    w[1] = ret();
    w[2] = addr(0, 0, 0);
    w[3] = ret();
    w[4] = mrs(9, MIDR_EL1);  // not covered
    w[5] = ret();
    return w;
}

std::vector<uint32_t> page_s() {
    std::vector<uint32_t> w(1024, 0);
    w[0] = addi(0, 0, 1);
    w[1] = ldr_u(3, 2, 3, 0);
    w[2] = addr(2, 2, 1);
    w[3] = str_u(3, 2, 3, 0);
    w[4] = addi(3, 3, 8);
    w[5] = subsi(8, 8, 1);
    w[6] = bcond(NE, -5);
    w[7] = mrs(9, MIDR_EL1);  // not covered
    w[8] = bl(2);
    w[9] = svc(0);
    w[10] = addi(0, 0, 3);
    w[11] = ret();
    return w;
}

struct UnitSpec {
    const uint8_t* code;
    const uint8_t* end;
    const uint64_t* tab;
    uint32_t nwords;
    std::vector<van_unit_link> links;
    std::vector<van_unit_exit> exits;
    uint32_t nics;
};

const UnitSpec kUnitA{rgnu_a, rgnu_a_end, rgnu_a_tab, 21, {{4096, 1}},
                      {{12, VAN_UNIT_EXIT_STEP}, {4096, VAN_UNIT_EXIT_BLOCK}}, 0};
const UnitSpec kUnitB{rgnu_b, rgnu_b_end, rgnu_b_tab, 32, {{4096, 0}}, {{4096, VAN_UNIT_EXIT_BLOCK}}, 1};
const UnitSpec kUnitC{rgnu_c, rgnu_c_end, rgnu_c_tab, 6, {}, {}, 0};
const UnitSpec kUnitS{rgnu_s, rgnu_s_end, rgnu_s_tab, 12, {}, {{28, VAN_UNIT_EXIT_STEP}}, 0};

// A van_unit for the page bytes at page (entries in the caller's storage).
van_unit make_unit(const UnitSpec& s, const uint8_t* page, uint32_t map, uint16_t* entries) {
    std::memset(entries, 0, 1024 * sizeof(uint16_t));
    for (uint32_t i = 0; i < s.nwords; ++i)
        if (s.tab[i]) entries[i] = uint16_t((s.tab[i] - reinterpret_cast<uint64_t>(s.code)) / 4);
    van_unit u{};
    u.abi = VAN_UNIT_ABI_VERSION;
    u.map = map;
    u.map_hash = van_unit_map_hash(map);
    u.profile_hash = van_unit_profile_hash();
    uint32_t words[1024];
    std::memcpy(words, page, sizeof words);
    u.index = van_code_hash(words, 1024);
    van_unit_digest(page, u.digest);
    u.code = s.code;
    u.code_size = uint64_t(s.end - s.code);
    u.entries = entries;
    u.links = s.links.empty() ? nullptr : s.links.data();
    u.nlinks = uint32_t(s.links.size());
    u.exits = s.exits.empty() ? nullptr : s.exits.data();
    u.nexits = uint32_t(s.exits.size());
    u.nics = s.nics;
    return u;
}

// One engine with the test pages, with or without the units.
struct World {
    testenv::Guest g;
    uint64_t handle = 0;
    uint16_t ent[4][1024];
    uint32_t map;

    World(bool units, uint32_t m = VAN_UNIT_MAP_PINNED, const van_engine_config* cfg = nullptr) : g(cfg), map(m) {
        g.load(kA, page_a());
        g.load(kB, page_b());
        g.load(kC, page_c());
        g.load(kS, page_s());
        for (uint64_t p = kData; p < kData + 0x2000; p += 0x1000) g.map(p);
        for (uint64_t p = kStack; p < kStackTop; p += 0x1000) g.map(p);
        for (uint64_t a = kData; a < kData + 0x2000; a += 8) g.wr64(a, a * 0x9e3779b97f4a7c15ull);
        if (units) CHECK_EQ(reg(), 0);
    }
    int reg() {
        van_unit u[3];
        size_t n = 0;
        if (map == VAN_UNIT_MAP_PINNED) {
            u[n] = make_unit(kUnitA, g.host(kA), map, ent[0]);
            n++;
            u[n] = make_unit(kUnitB, g.host(kB), map, ent[1]);
            n++;
            u[n] = make_unit(kUnitC, g.host(kC), map, ent[2]);
            n++;
        } else {
            u[n] = make_unit(kUnitS, g.host(kS), map, ent[3]);
            n++;
        }
        return van_engine_register_units(g.e, u, n, &handle);
    }
    void reset() {
        van_cpu_state_init(&g.st);
        g.st.sp = kStackTop;
    }
};



// The reference and the region run end in the same state.
bool same(World& r, World& u, const char* what) {
    bool ok = true;
    auto diff = [&](const char* n, uint64_t a, uint64_t b) {
        if (a == b) return;
        std::fprintf(stderr, "%s: %s gadgets 0x%llx region 0x%llx\n", what, n, (unsigned long long)a,
                     (unsigned long long)b);
        ok = false;
    };
    for (int i = 0; i < 31; ++i) {
        char name[8];
        std::snprintf(name, sizeof name, "x%d", i);
        diff(name, r.g.st.x[i], u.g.st.x[i]);
    }
    diff("sp", r.g.st.sp, u.g.st.sp);
    diff("pc", r.g.st.pc, u.g.st.pc);
    diff("nzcv", r.g.st.pstate & 0xf0000000u, u.g.st.pstate & 0xf0000000u);
    diff("exit", r.g.ex.kind, u.g.ex.kind);
    diff("exit pc", r.g.ex.pc, u.g.ex.pc);
    diff("fault_addr", r.g.ex.fault_addr, u.g.ex.fault_addr);
    diff("access", r.g.ex.access, u.g.ex.access);
    diff("fault", r.g.ex.fault, u.g.ex.fault);
    diff("insn", r.g.ex.insn, u.g.ex.insn);
    diff("esr", r.g.ex.esr, u.g.ex.esr);
    for (uint64_t p : {kData, kData + 0x1000, kStack, kStack + 0x1000, kStack + 0x2000}) {
        uint8_t* a = r.g.host(p);
        uint8_t* b = u.g.host(p);
        if (a && b && std::memcmp(a, b, 4096) != 0) {
            std::fprintf(stderr, "%s: memory of page 0x%llx differs\n", what, (unsigned long long)p);
            ok = false;
        }
    }
    return ok;
}

// Runs both worlds from the same state (set by f) at pc; checks the ends.
template <class F>
void run_both(World& r, World& u, uint64_t pc, F&& f, const char* what, uint64_t budget = 0) {
    r.reset();
    u.reset();
    f(r.g.st);
    f(u.g.st);
    r.g.run(pc, budget);
    u.g.run(pc, budget);
    CHECK(same(r, u, what));
}

van_stats stats(World& w) { return w.g.stats(); }

}  // namespace

// Straight-line code, an instruction the unit does not cover (its exit block
// ends before the next covered word, whose head enters the unit again), SVC,
// and entries in the middle of the unit.
TEST(rgn_straight_line) {
    World r(false), u(true);
    for (uint64_t start : {kA, kA + 4, kA + 8, kA + 16}) {
        run_both(r, u, start, [](van_cpu_state& s) {
            s.x[0] = 5;
            s.x[1] = 7;
            s.x[9] = 3;
        }, "straight");
        CHECK_EQ(u.g.ex.kind, VAN_EXIT_SYSCALL);
        CHECK_EQ(u.g.ex.pc, kA + 24);
        CHECK_EQ(u.g.st.x[9], start < kA + 12 ? 0x000F0010ull : 3ull);  // MIDR, on gadgets
    }
    const van_stats s = stats(u);
    CHECK_EQ(s.rgn_enters, 7u);    // the heads at 0, 4, 8, 16, and at 16 after each exit block of w3
    CHECK_EQ(s.rgn_exits, 3u);     // w3 thrice through its exit link
    CHECK_EQ(s.rgn_syscalls, 4u);
    CHECK_EQ(stats(r).rgn_enters, 0u);
}

// A loop with loads and stores: cold TLB (fills), crossing into the next
// data page, a back edge with polls, the budget, insns_entered.
TEST(rgn_loop_memory) {
    World r(false), u(true);
    run_both(r, u, kA + 24, [](van_cpu_state& s) {
        s.x[1] = 3;
        s.x[3] = kData + 0xf00;
        s.x[8] = 64;
    }, "loop");
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_SYSCALL);
    const van_stats s = stats(u);
    CHECK_EQ(s.rgn_enters, 1u);
    CHECK(s.rgn_fills >= 2);
    CHECK_EQ(s.rgn_polls, 0u);
    CHECK_EQ(s.insns_entered, 64u * 6 + 1);  // every instruction region code ran, charged once
}

// Faults in the middle of a unit are precise and restartable: an unmapped
// page (translation), a read-only page (permission on the store).
TEST(rgn_fault_precise) {
    World r(false), u(true);
    for (World* w : {&r, &u}) w->g.pages.erase(kData + 0x1000);
    auto init = [](van_cpu_state& s) {
        s.x[1] = 3;
        s.x[3] = kData + 0xf00;
        s.x[8] = 64;
    };
    run_both(r, u, kA + 24, init, "fault: unmapped");
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(u.g.ex.pc, kA + 24);
    CHECK_EQ(u.g.ex.fault_addr, kData + 0x1000);
    CHECK(stats(u).rgn_steps >= 1);
    // mapped read-only: the load runs, the store faults
    for (World* w : {&r, &u}) {
        uint8_t* h = w->g.map(kData + 0x1000, VAN_PROT_READ);
        for (uint64_t a = 0; a < 0x1000; a += 8) {
            const uint64_t v = (kData + 0x1000 + a) * 0x9e3779b97f4a7c15ull;
            std::memcpy(h + a, &v, 8);
        }
        w->g.resume();
    }
    CHECK(same(r, u, "fault: read-only"));
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(u.g.ex.pc, kA + 32);
    CHECK_EQ(u.g.ex.fault, VAN_FAULT_PERMISSION);
    // writable: the run completes from the faulting store
    for (World* w : {&r, &u}) {
        w->g.pages[kData + 0x1000].prot = VAN_PROT_READ | VAN_PROT_WRITE;
        van_aspace_invalidate(w->g.as, kData + 0x1000, 0x1000);
        w->g.resume();
    }
    CHECK(same(r, u, "fault: resumed"));
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_SYSCALL);
}

// An access that crosses a page never hits a probe: the fill helper refuses
// it and the gadget path runs it; a register of the register file.
TEST(rgn_page_cross) {
    World r(false), u(true);
    run_both(r, u, kA + 52, [](van_cpu_state& s) { s.x[3] = kData + 0xff8; }, "cross");
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_SYSCALL);
    CHECK_EQ(u.g.st.x[5], u.g.st.x[2]);
    CHECK(stats(u).rgn_steps >= 1);
    run_both(r, u, kA + 52, [](van_cpu_state& s) { s.x[3] = kData + 0x100; }, "no cross");
}

// A link to another unit (resolved once), a call and return inside it.
TEST(rgn_link_and_calls) {
    World r(false), u(true);
    run_both(r, u, kA + 64, [](van_cpu_state& s) {
        s.x[0] = 1;
        s.x[1] = 2;
    }, "link");
    CHECK_EQ(u.g.ex.pc, kB + 16);
    van_stats s = stats(u);
    CHECK_EQ(s.rgn_enters, 1u);  // the link and the call stay native
    CHECK_EQ(s.rgn_resolves, 1u);
    run_both(r, u, kA + 64, [](van_cpu_state& s2) { s2.x[1] = 9; }, "link again");
    s = stats(u);
    CHECK_EQ(s.rgn_enters, 2u);
    CHECK_EQ(s.rgn_resolves, 1u);  // patched
    // a call through a link slot into unit C and the ring's return
    run_both(r, u, kB + 60, [](van_cpu_state& s2) {
        s2.x[0] = 4;
        s2.x[1] = 5;
    }, "call link");
    CHECK_EQ(u.g.ex.pc, kB + 72);
}

// Recursion through the stack: the SP window, the ring hit, and its
// overflow past 32 entries (older returns go through the native table).
TEST(rgn_ring_and_stack) {
    World r(false), u(true);
    for (uint64_t depth : {1ull, 5ull, 31ull, 32ull, 33ull, 40ull, 100ull}) {
        run_both(r, u, kB + 24, [depth](van_cpu_state& s) {
            s.x[9] = depth;
            s.x[10] = 0;
        }, "recursion");
        CHECK_EQ(u.g.ex.pc, kB + 32);
        CHECK_EQ(u.g.st.x[10], depth);
        CHECK_EQ(u.g.st.sp, kStackTop);
    }
    const van_stats s = stats(u);
    CHECK_EQ(s.rgn_enters, 7u);
    CHECK(s.rgn_resolves > 0);  // returns past the ring's depth
    CHECK(u.g.c->a.spw_va == kStackTop - 0x1000 || u.g.c->a.spw_va == kStackTop - 0x2000);
    // SP misaligned: the gadget path raises SP alignment at the store
    run_both(r, u, kB + 24, [](van_cpu_state& st) {
        st.x[9] = 3;
        st.sp = kStackTop - 8;
    }, "sp misaligned");
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_SP_ALIGNMENT);
    CHECK_EQ(u.g.ex.pc, kB + 32);
}

// BLR through the inline cache (filled once, monomorphic), the native table,
// a target the unit does not cover (the gadget path), BR inside the page,
// a misaligned target, and RET to another place than the call's.
TEST(rgn_indirect) {
    World r(false), u(true);
    for (int rep = 0; rep < 3; ++rep)
        for (uint64_t t : {kC, kC + 8, kC, kC + 16, kC + 8}) {
            run_both(r, u, kB + 72, [t](van_cpu_state& s) {
                s.x[0] = 3;
                s.x[1] = 4;
                s.x[11] = t;
            }, "blr");
            CHECK_EQ(u.g.ex.pc, kB + 84);
        }
    const uint64_t* ic = reinterpret_cast<const uint64_t*>(u.g.as->bindings.at(kB)) + 0x90 / 8;
    CHECK_EQ(ic[0], kC);  // the first target filled it and kept it
    const van_stats s = stats(u);
    CHECK(s.rgn_indirect >= 3);  // C+16 is not covered: the gadget path each time
    for (uint64_t t : {kB + 88, kB + 96, kB + 90, kC + 8}) {
        run_both(r, u, kB + 84, [t](van_cpu_state& st) { st.x[11] = t; }, "br");
    }
    run_both(r, u, kB + 104, [](van_cpu_state&) {}, "ret elsewhere");
    CHECK_EQ(u.g.ex.pc, kB + 128);
}

// The budget around a unit: a run passes it by at most VAN_RGN_POLL_GAP
// instructions and resumes where it stopped.
TEST(rgn_budget) {
    World r(false), u(true);
    for (uint64_t budget : {1ull, 10ull, 1000ull, 5000ull}) {
        u.reset();
        u.g.st.x[8] = 100000;
        const uint64_t before = stats(u).insns_entered;
        u.g.run(kA + 68, budget);
        CHECK_EQ(u.g.ex.kind, VAN_EXIT_BUDGET);
        const uint64_t ran = stats(u).insns_entered - before;
        CHECK(ran <= budget + VAN_RGN_POLL_GAP + 3);
        CHECK(u.g.ex.pc >= kA + 68 && u.g.ex.pc <= kA + 76);
        CHECK_EQ(u.g.st.x[0] + u.g.st.x[8], 100000ull);
        u.g.resume();  // to the end
        CHECK_EQ(u.g.ex.kind, VAN_EXIT_SYSCALL);
        CHECK_EQ(u.g.st.x[0], 100000ull);
    }
    CHECK(stats(u).rgn_polls >= 4);
    (void)r;
}

// Pending bits set by another thread while a unit loops: the vCPU leaves
// at a poll, at the back edge, and resumes there.
TEST(rgn_pending_from_thread) {
    World u(true);
    u.reset();
    u.g.st.x[8] = 1ull << 40;
    std::atomic<bool> done{false};
    std::thread t([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        van_cpu_post(u.g.c, VAN_PENDING_IRQ);
        for (int i = 0; i < 5000 && !done.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!done.load()) van_cpu_post(u.g.c, VAN_PENDING_STOP);
    });
    u.g.run(kA + 68);
    done = true;
    t.join();
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_IRQ);
    CHECK_EQ(u.g.ex.pc, kA + 76);
    CHECK_EQ(u.g.st.x[0] + u.g.st.x[8], 1ull << 40);
    CHECK_EQ(van_cpu_pending(u.g.c), uint32_t(VAN_PENDING_IRQ));
    van_cpu_clear(u.g.c, VAN_PENDING_IRQ);
    u.g.st.x[8] = 10;
    const uint64_t x0 = u.g.st.x[0];
    u.g.resume();
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_SYSCALL);
    CHECK_EQ(u.g.st.x[0], x0 + 10);
}

namespace {
van_cpu* g_sig_cpu = nullptr;
void on_signal(int) { van_cpu_post(g_sig_cpu, VAN_PENDING_KICK); }
}  // namespace

// An interrupt arriving as a signal on the vCPU's thread while it loops in a
// unit (the handler runs on the host stack below van_enter's frame).
TEST(rgn_signal_in_loop) {
#if defined(VAN_TEST_TSAN)
    // ThreadSanitizer holds a signal back until its thread makes an
    // instrumented call, which a vCPU looping in unit code never does.
    std::printf("rgn_signal_in_loop: not under ThreadSanitizer (it defers signals)\n");
    return;
#endif
    World u(true);
    struct sigaction sa{}, old{};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, &old);
    g_sig_cpu = u.g.c;
    u.reset();
    u.g.st.x[8] = 1ull << 40;
    const pthread_t self = pthread_self();
    std::atomic<bool> done{false};
    std::thread t([&] {
        for (int i = 0; i < 5000 && !done.load(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(i < 10 ? 5 : 1));
            pthread_kill(self, SIGUSR2);
        }
        if (!done.load()) van_cpu_post(u.g.c, VAN_PENDING_STOP);
    });
    u.g.run(kA + 68);
    done = true;
    t.join();
    sigaction(SIGUSR2, &old, nullptr);
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_IRQ);
    CHECK(u.g.ex.pending & VAN_PENDING_KICK);
    CHECK_EQ(u.g.st.x[0] + u.g.st.x[8], 1ull << 40);
    CHECK(stats(u).rgn_polls >= 1);
}

// van_run_step never enters unit code.
TEST(rgn_single_step) {
    World r(false), u(true);
    for (World* w : {&r, &u}) {
        w->reset();
        w->g.st.x[0] = 5;
        w->g.st.x[1] = 7;
        w->g.st.pc = kA;
        for (int i = 0; i < 6 && w->g.ex.kind != VAN_EXIT_SYSCALL; ++i) van_run_step(w->g.c, &w->g.st, &w->g.ex);
    }
    CHECK(same(r, u, "step"));
    CHECK_EQ(stats(u).rgn_enters, 0u);
}

// The state map: every guest register in the register file (unit S).
TEST(rgn_state_map) {
    World r(false, VAN_UNIT_MAP_STATE), u(true, VAN_UNIT_MAP_STATE);
    run_both(r, u, kS, [](van_cpu_state& s) {
        s.x[0] = 1;
        s.x[1] = 3;
        s.x[3] = kData + 0xfc0;
        s.x[8] = 20;
    }, "state map");
    CHECK_EQ(u.g.ex.pc, kS + 40);
    const van_stats s = stats(u);
    CHECK_EQ(s.rgn_enters, 2u);  // and after w7's exit block
    CHECK_EQ(s.rgn_exits, 1u);
    // a unit of the other map is refused once the map is fixed
    uint16_t ent[1024];
    van_unit a = make_unit(kUnitA, u.g.host(kA), VAN_UNIT_MAP_PINNED, ent);
    uint64_t h = 0;
    CHECK_EQ(van_engine_register_units(u.g.e, &a, 1, &h), uint64_t(VAN_UNIT_E_ABI));
}

namespace {

constexpr uint64_t kI = 0x106000;

// A guest page that runs IC IVAU on x1, x8 times, then SVC.
std::vector<uint32_t> page_ivau() {
    std::vector<uint32_t> w(1024, 0);
    w[0] = a64::ic_ivau(1);
    w[1] = subsi(8, 8, 1);
    w[2] = bcond(NE, -2);
    w[3] = svc(0);
    return w;
}

// Another address space of a world's engine over the same host pages, at
// the VAs given (va -> host page).
struct Space {
    std::map<uint64_t, testenv::Guest::Page> pages;
    van_aspace* as = nullptr;
    static int translate(void* ctx, uint64_t va, uint32_t, van_page* out) {
        auto* s = static_cast<Space*>(ctx);
        auto it = s->pages.find(va);
        if (it == s->pages.end()) return -1;
        out->host = it->second.host;
        out->prot = it->second.prot;
        return 0;
    }
    explicit Space(van_engine* e) {
        const van_mmu_ops ops{&Space::translate};
        as = van_aspace_create(e, &ops, this);
    }
    void alias(testenv::Guest& g, uint64_t from, uint64_t to) { pages[to] = g.pages.at(from); }
};

}  // namespace

// Every way a binding dies: host invalidation, a TLB flush, an invalidation
// of the range, unregistration, new code on the page (no match any more);
// translations made before a registration keep running on gadgets.
TEST(rgn_kills) {
    World r(false), u(true);
    auto loop = [&](const char* what) {
        run_both(r, u, kA + 24, [](van_cpu_state& s) {
            s.x[1] = 3;
            s.x[3] = kData + 0x100;
            s.x[8] = 8;
        }, what);
    };
    loop("first");
    CHECK(u.g.as->bindings.count(kA) == 1);
    const uint64_t b0 = stats(u).rgn_bindings;
    van_engine_invalidate_code(u.g.e, u.g.host(kA), 4096);
    CHECK(u.g.as->bindings.count(kA) == 0);
    loop("after host invalidation");
    CHECK_EQ(stats(u).rgn_bindings, b0 + 1);
    van_aspace_flush_tlb(u.g.as, kA, 4096);
    CHECK(u.g.as->bindings.count(kA) == 0);
    CHECK_EQ(u.g.c->a.spw_va, VAN_RGN_TLB_INVALID);
    loop("after a TLB flush");
    van_aspace_invalidate(u.g.as, kA, 4096);
    CHECK(u.g.as->bindings.count(kA) == 0);
    loop("after an invalidation");
    CHECK_EQ(stats(u).rgn_bindings, b0 + 3);
    // unregistration: gadgets from then on
    const uint64_t enters = stats(u).rgn_enters;
    van_engine_unregister_units(u.g.e, u.handle);
    CHECK(u.g.as->bindings.empty());
    loop("after unregistration");
    CHECK_EQ(stats(u).rgn_enters, enters);
    // registered again: translations made before it keep their gadgets
    CHECK_EQ(u.reg(), 0);
    loop("registered again");
    CHECK_EQ(stats(u).rgn_enters, enters);
    van_engine_invalidate_code(u.g.e, u.g.host(kA), 4096);
    loop("made again");
    CHECK_EQ(stats(u).rgn_enters, enters + 1);
    // new code on the page: the unit no longer matches its bytes
    for (World* w : {&r, &u}) {
        w->g.code(kA + 28, {addi(2, 2, 9)});
        van_engine_invalidate_code(w->g.e, w->g.host(kA), 4096);
    }
    loop("new code");
    CHECK_EQ(stats(u).rgn_enters, enters + 1);
    CHECK(u.g.as->bindings.count(kA) == 0);
}

// An index equal to the page's with another digest matches nothing.
TEST(rgn_digest_mismatch) {
    World r(false), u(false);
    uint16_t ent[1024];
    van_unit a = make_unit(kUnitA, u.g.host(kA), VAN_UNIT_MAP_PINNED, ent);
    a.digest[3] ^= 0x40;
    uint64_t h = 0;
    CHECK_EQ(van_engine_register_units(u.g.e, &a, 1, &h), 0);
    run_both(r, u, kA, [](van_cpu_state& s) { s.x[0] = 1; }, "digest");
    CHECK_EQ(stats(u).rgn_enters, 0u);
    CHECK_EQ(stats(u).rgn_frames_matched, 0u);
}

// Copies of head blocks in another address space mapping the same frames
// are bound there; a third space maps the unit's page at another VA (every
// VA-dependent value comes from its binding).
TEST(rgn_spaces) {
    World r(false), u(true);
    run_both(r, u, kA + 64, [](van_cpu_state& s) { s.x[1] = 2; }, "space 1");
    Space s2(u.g.e);
    for (uint64_t p : {kA, kB, kC, kData, kData + 0x1000, kStack, kStack + 0x1000, kStack + 0x2000})
        s2.alias(u.g, p, p);
    van_cpu_set_aspace(u.g.c, s2.as);
    const van_stats before = stats(u);
    run_both(r, u, kA + 64, [](van_cpu_state& s) { s.x[1] = 2; }, "space 2");
    const van_stats after = stats(u);
    CHECK(after.blocks_cloned > before.blocks_cloned);
    CHECK_EQ(after.rgn_enters, before.rgn_enters + 1);
    CHECK(s2.as->bindings.count(kA) == 1 && s2.as->bindings.count(kB) == 1);
    CHECK(s2.as->bindings.at(kA) != u.g.as->bindings.at(kA));
    // B at another VA: ADR and the call's return address follow the binding
    constexpr uint64_t kB3 = 0x501000;
    Space s3(u.g.e);
    s3.alias(u.g, kB, kB3);
    for (uint64_t p : {kStack, kStack + 0x1000, kStack + 0x2000}) s3.alias(u.g, p, p);
    van_cpu_set_aspace(u.g.c, s3.as);
    r.g.load(kB3, page_b());
    u.reset();
    r.reset();
    u.g.run(kB3 + 104);
    r.g.run(kB3 + 104);
    CHECK(same(r, u, "space 3"));
    CHECK_EQ(u.g.ex.pc, kB3 + 128);
    CHECK_EQ(u.g.st.x[30], kB3 + 120);
    CHECK(s3.as->bindings.count(kB3) == 1);
    van_cpu_set_aspace(u.g.c, u.g.as);
    van_aspace_destroy(s3.as);
    van_aspace_destroy(s2.as);
}

// A profiling engine counts entries into head blocks.
TEST(rgn_profile) {
    van_engine_config cfg{};
    cfg.flags = VAN_ENGINE_F_PROFILE;
    World r(false, VAN_UNIT_MAP_PINNED, &cfg), u(true, VAN_UNIT_MAP_PINNED, &cfg);
    for (int i = 0; i < 3; ++i) run_both(r, u, kA, [](van_cpu_state& s) { s.x[0] = 1; }, "profile");
    std::vector<van_profile_entry> pe(van_engine_profile_size(u.g.e));
    van_engine_profile_read(u.g.e, 0, pe.data(), pe.size());
    uint64_t head = 0;
    for (const van_profile_entry& p : pe)
        if (p.nwords == 6) head = p.count;  // the block at A+0 as the gadget path cuts it
    CHECK_EQ(head, 3u);
    CHECK_EQ(stats(u).rgn_enters, 6u);
}

// The indirect resolver only tries the engine mutex: while another thread
// holds it, the branch takes the gadget path (whose blocks exist already, so
// nothing needs the mutex).
TEST(rgn_resolver_busy) {
    World r(false), u(true);
    // the blocks at B+72 (IC filled with C+0) and C+8 (not in either table)
    run_both(r, u, kB + 72, [](van_cpu_state& s) { s.x[11] = kC; }, "warm 1");
    run_both(r, u, kC + 8, [](van_cpu_state& s) { s.x[30] = kB + 76; }, "warm 2");
    const van_stats before = stats(u);
    std::atomic<int> phase{0};
    std::thread t([&] {
        u.g.e->mu.lock();
        phase = 1;
        for (int i = 0; i < 2000 && phase.load() == 1; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        u.g.e->mu.unlock();
    });
    while (phase.load() == 0) std::this_thread::yield();
    r.reset();
    u.reset();
    for (World* w : {&r, &u}) {
        w->g.st.x[0] = 3;
        w->g.st.x[1] = 4;
        w->g.st.x[11] = kC + 8;
    }
    u.g.run(kB + 72);
    phase = 2;
    t.join();
    r.g.run(kB + 72);
    CHECK(same(r, u, "busy"));
    const van_stats s = stats(u);
    CHECK_EQ(s.rgn_indirect, before.rgn_indirect + 1);
    CHECK_EQ(s.rgn_resolves, before.rgn_resolves + 1);
}

// Bindings die while their vCPU runs their code: host invalidations from a
// thread and IC IVAU from a second vCPU of the same space; the looping vCPU
// is bound before they start, leaves at its next poll, binds again and runs
// unit code once they have ended (while they go on, a head translation that
// races with one runs once without its head, so how often it binds
// meanwhile depends on the host's speed) and its count stays exact.
TEST(rgn_kill_while_running) {
    World u(true);
    u.g.load(kI, page_ivau());
    van_cpu* c2 = van_cpu_create(u.g.e);
    van_cpu_set_aspace(c2, u.g.as);
    u.reset();
    u.g.st.x[8] = 1ull << 40;
    u.g.st.pc = kA + 68;
    // bound and running before the invalidations start
    uint32_t kind = van_run(u.g.c, &u.g.st, 200000, &u.g.ex);
    bool exact = u.g.st.x[0] + u.g.st.x[8] == (1ull << 40);
    const van_stats before = stats(u);
    CHECK(kind == VAN_EXIT_BUDGET);
    CHECK(before.rgn_bindings >= 1);
    CHECK(before.rgn_enters >= 1);
    std::atomic<bool> stop{false};
    std::atomic<int> ended{0};  // the killer and the IC IVAU vCPU done
    std::thread killer([&] {
        for (int i = 0; i < 200 && !stop.load(); ++i) {
            van_engine_invalidate_code(u.g.e, u.g.host(kA), 4096);
            std::this_thread::sleep_for(std::chrono::microseconds(500));
        }
        ended++;
    });
    std::atomic<uint32_t> ivau_exit{0};
    std::thread ivau([&] {
        van_cpu_state st{};
        van_cpu_state_init(&st);
        st.x[1] = kA;
        st.x[8] = 2000;
        st.pc = kI;
        van_exit ex{};
        ivau_exit = van_run(c2, &st, 0, &ex);
        ended++;
    });
    std::thread watchdog([&] {
        for (int i = 0; i < 20000 && !stop.load(); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (!stop.load()) van_cpu_post(u.g.c, VAN_PENDING_STOP);
    });
    // runs go on until the invalidations have ended and three more runs
    // followed them (bounded: the watchdog stops the vCPU after 20 s)
    van_stats at_end{};
    int after = -1;
    for (int runs = 0; runs < 1000000 && after < 3; ++runs) {
        kind = van_run(u.g.c, &u.g.st, 200000, &u.g.ex);
        exact = exact && u.g.st.x[0] + u.g.st.x[8] == (1ull << 40);
        if (kind != VAN_EXIT_BUDGET) break;
        if (after >= 0) {
            ++after;
        } else if (ended.load() == 2) {
            at_end = stats(u);
            after = 0;
        }
    }
    killer.join();
    ivau.join();
    stop = true;
    watchdog.join();
    CHECK(exact);
    CHECK(kind == VAN_EXIT_BUDGET);
    CHECK_EQ(after, 3);
    CHECK_EQ(ivau_exit.load(), uint32_t(VAN_EXIT_SYSCALL));
    const van_stats s = stats(u);
    // the binding of the first run died and the vCPU bound the page again,
    // and it ran unit code after the last invalidation
    CHECK(s.rgn_bindings > before.rgn_bindings);
    CHECK(s.rgn_enters > at_end.rgn_enters);
    van_cpu_destroy(c2);
}

// The dispatcher enters a head block it puts in the gadget table into the
// native table too: gadget code's BR to a covered word, then region code's
// indirect branch to it hits the native table without the resolver.
TEST(rgn_dispatcher_fills_table) {
    constexpr uint64_t kG = 0x107000;  // a page without a unit: br x11
    World r(false), u(true);
    for (World* w : {&r, &u}) w->g.load(kG, {br(11)});
    run_both(r, u, kG, [](van_cpu_state& s) {
        s.x[0] = 3;
        s.x[11] = kC + 8;
        s.x[30] = kB + 76;
    }, "gadget br");
    CHECK_EQ(u.g.ex.pc, kB + 84);
    const NtEntry* t = u.g.as->ntab;
    CHECK(t != nullptr);
    const uint32_t i = uint32_t(((kC + 8) ^ ((kC + 8) >> VAN_RGN_NT_SHIFT)) >> 2) & (VAN_RGN_NT_ENTRIES - 1);
    if (t) {
        CHECK_EQ(t[i].pc, kC + 8);
        CHECK(t[i].rec && t[i].rec->binding == u.g.as->bindings.at(kC));
    }
    CHECK_EQ(u.g.c->a.ntab, static_cast<const void*>(t));
    const uint64_t resolves = stats(u).rgn_resolves;
    // region code's BLR to C+8 with the IC holding C+0: the table hits
    run_both(r, u, kB + 72, [](van_cpu_state& s) { s.x[11] = kC; }, "fill the IC");
    run_both(r, u, kB + 72, [](van_cpu_state& s) { s.x[11] = kC + 8; }, "table hit");
    CHECK_EQ(stats(u).rgn_resolves, resolves + 1);  // only the IC's first fill
}

// An uncovered target of an indirect branch: the first one asks the
// resolver, which records the target in the site's IC and the native table;
// later ones take the gadget path's indirect branch from there without it,
// with the gadget path's results (RET past the ring the same way).
TEST(rgn_uncovered_target) {
    World r(false), u(true);
    for (int rep = 0; rep < 3; ++rep) {
        run_both(r, u, kB + 72, [](van_cpu_state& s) {
            s.x[0] = 3;
            s.x[1] = 4;
            s.x[11] = kC + 16;
        }, "blr uncovered");
        CHECK_EQ(u.g.ex.pc, kB + 84);
    }
    van_stats s = stats(u);
    CHECK_EQ(s.rgn_resolves, 1u);
    CHECK_EQ(s.rgn_indirect, 3u);
    const uint64_t* ic = reinterpret_cast<const uint64_t*>(u.g.as->bindings.at(kB)) + 0x90 / 8;
    CHECK_EQ(ic[0], kC + 16);
    const auto* rec = reinterpret_cast<const RgnRec*>(ic[1]);
    CHECK(rec && rec->entry == reinterpret_cast<const void*>(&van::van_rgn_gadget_target_p));
    CHECK(rec && reinterpret_cast<uint64_t>(rec->binding) == kC + 16);
    const NtEntry* t = u.g.as->ntab;
    const uint32_t i = uint32_t(((kC + 16) ^ ((kC + 16) >> VAN_RGN_NT_SHIFT)) >> 2) & (VAN_RGN_NT_ENTRIES - 1);
    CHECK(t && t[i].pc == kC + 16 && t[i].rec == rec);
    // RET to a word no unit covers, twice: the table's record the second time
    for (int rep = 0; rep < 2; ++rep) run_both(r, u, kB + 104, [](van_cpu_state&) {}, "ret elsewhere");
    s = stats(u);
    CHECK_EQ(s.rgn_resolves, 2u);
    CHECK_EQ(u.g.ex.pc, kB + 128);
}

// An empty region ring entry: a RET whose register holds VAN_RGN_NO_PC
// matches it and takes the gadget path's indirect branch to BranchAddr of
// that value; selecting another space clears the ring.
TEST(rgn_ring_empty_entry) {
    World r(false), u(true);
    run_both(r, u, kB + 20, [](van_cpu_state& s) { s.x[30] = VAN_RGN_NO_PC; }, "ret to NO_PC");
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(u.g.ex.pc, ~uint64_t(3));
    CHECK_EQ(stats(u).rgn_indirect, 1u);
    // a call leaves an entry; another space's selection clears it
    run_both(r, u, kB, [](van_cpu_state&) {}, "call");
    Space s2(u.g.e);
    van_cpu_set_aspace(u.g.c, s2.as);
    van_cpu_set_aspace(u.g.c, u.g.as);
    CHECK(u.g.c->a.rr_top == &u.g.c->a.rr[0]);
    bool empty = true;
    for (const auto& e : u.g.c->a.rr) empty = empty && e.pc == VAN_RGN_NO_PC;
    CHECK(empty);
    van_aspace_destroy(s2.as);
}

// A link whose target page is not mapped raises the gadget path's
// instruction abort there and stays unresolved: once the page is mapped the
// link goes native.
TEST(rgn_link_unmapped) {
    World r(false), u(true);
    testenv::Guest::Page b[2];
    b[0] = r.g.pages.at(kB);
    b[1] = u.g.pages.at(kB);
    r.g.pages.erase(kB);
    u.g.pages.erase(kB);
    run_both(r, u, kA + 64, [](van_cpu_state&) {}, "unmapped target");
    CHECK_EQ(u.g.ex.kind, VAN_EXIT_PAGE_FAULT);
    CHECK_EQ(u.g.ex.pc, kB);
    CHECK_EQ(u.g.ex.access, VAN_ACCESS_EXEC);
    const uint64_t* slot = reinterpret_cast<const uint64_t*>(u.g.as->bindings.at(kA)) + VAN_RGN_BND_SLOTS / 8;
    CHECK_EQ(slot[0], reinterpret_cast<uint64_t>(&van::van_rgn_link_resolve));
    r.g.pages[kB] = b[0];
    u.g.pages[kB] = b[1];
    const uint64_t enters = stats(u).rgn_enters;
    run_both(r, u, kA + 64, [](van_cpu_state& s) { s.x[1] = 1; }, "mapped target");
    CHECK_EQ(u.g.ex.pc, kB + 16);
    CHECK_EQ(stats(u).rgn_enters, enters + 1);  // the link went native
    CHECK(slot[1] == reinterpret_cast<uint64_t>(u.g.as->bindings.at(kB)));
}

// Killing a binding resets what leads into it: another binding's link slot
// and IC slot, and its native-table entries; the next transitions resolve
// again.
TEST(rgn_kill_resets_incoming) {
    World r(false), u(true);
    run_both(r, u, kB + 60, [](van_cpu_state& s) { s.x[1] = 1; }, "link to C");
    run_both(r, u, kB + 72, [](van_cpu_state& s) { s.x[11] = kC; }, "IC to C");
    const uint64_t* bb = reinterpret_cast<const uint64_t*>(u.g.as->bindings.at(kB));
    const uint64_t* link0 = bb + VAN_RGN_BND_SLOTS / 8;
    const uint64_t* ic0 = link0 + 2;
    Binding* c0 = u.g.as->bindings.at(kC);
    CHECK_EQ(link0[1], reinterpret_cast<uint64_t>(c0));
    CHECK_EQ(ic0[0], kC);
    const NtEntry* t = u.g.as->ntab;
    const uint32_t i = uint32_t((kC ^ (kC >> VAN_RGN_NT_SHIFT)) >> 2) & (VAN_RGN_NT_ENTRIES - 1);
    CHECK(t && t[i].pc == kC);
    van_engine_invalidate_code(u.g.e, u.g.host(kC), 4096);
    CHECK_EQ(link0[0], reinterpret_cast<uint64_t>(&van::van_rgn_link_resolve));
    CHECK_EQ(link0[1], reinterpret_cast<uint64_t>(bb));
    CHECK_EQ(ic0[0], VAN_RGN_NO_PC);
    CHECK_EQ(ic0[1], 0ull);
    CHECK(t && t[i].pc == VAN_RGN_NO_PC);
    run_both(r, u, kB + 60, [](van_cpu_state& s) { s.x[1] = 2; }, "link again");
    run_both(r, u, kB + 72, [](van_cpu_state& s) { s.x[11] = kC; }, "IC again");
    CHECK_EQ(ic0[0], kC);
    CHECK(u.g.as->bindings.at(kC) != nullptr);
}

#if defined(VAN_ENGINE_TEST_HOOKS)
// ---- engine-region-race: orderings forced through the interleaving points ----------
//
// Built into engine_region_race (van_engine_hooked) only. Each case pins one
// ordering of a vCPU's lookup of a page's unit against another thread's
// invalidation of that page (whose bytes changed): a vCPU that entered
// van_run before the invalidation returned may run the old code or the new
// (Arm ARM B2.2.5), one that entered after it runs the new code only.

namespace {

using van::TestPoint;

constexpr auto kWait = std::chrono::seconds(10);

[[noreturn]] void give_up(const char* what) {
    std::fprintf(stderr, "engine-region-race: bounded wait expired: %s\n", what);
    std::fflush(stderr);
    std::_Exit(1);  // threads may be parked in hooks: no orderly teardown
}

// A pause of one thread at one point (cpu null: the invalidating thread), or
// an action run there instead.
struct Pause {
    van_cpu* cpu = nullptr;
    TestPoint point{};
    uint64_t page = 0;
    void (*action)(void*) = nullptr;
    void* arg = nullptr;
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
        if (x.action) {
            lk.unlock();
            x.action(x.arg);
            return;
        }
        if (!g_cv.wait_for(lk, kWait, [&] { return x.released; })) give_up("pause never released");
        return;
    }
}

void arm(int slot, van_cpu* c, TestPoint p, uint64_t page, void (*action)(void*) = nullptr, void* arg = nullptr) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_pause[slot] = Pause{c, p, page, action, arg, true, false, false};
}
void wait_arrived(int slot) {
    std::unique_lock<std::mutex> lk(g_mu);
    if (!g_cv.wait_for(lk, kWait, [&] { return g_pause[slot].arrived; })) give_up("a thread never reached its pause");
}
bool arrived(int slot) {
    std::lock_guard<std::mutex> lk(g_mu);
    return g_pause[slot].arrived;
}
void release(int slot) {
    std::lock_guard<std::mutex> lk(g_mu);
    g_pause[slot].released = true;
    g_cv.notify_all();
}

struct Hooked {
    Hooked() { van::test_hook.store(&hook, std::memory_order_release); }
    ~Hooked() {
        van::test_hook.store(nullptr, std::memory_order_release);
        std::lock_guard<std::mutex> lk(g_mu);
        for (Pause& x : g_pause) x = Pause{};
    }
};

// A run of vCPU c from pc with x0, x1, x8, x11 and x30 set (SP at the stack
// top); returns x0.
uint64_t run_from(van_cpu* c, uint64_t pc, uint64_t x0, uint64_t x1, uint64_t x8, uint64_t x11 = 0,
                  uint64_t x30 = 0, van_exit* out = nullptr) {
    van_cpu_state st{};
    van_cpu_state_init(&st);
    st.sp = kStackTop;
    st.x[0] = x0;
    st.x[1] = x1;
    st.x[8] = x8;
    st.x[11] = x11;
    st.x[30] = x30;
    st.pc = pc;
    van_exit ex{};
    van_run(c, &st, 0, &ex);
    if (out) *out = ex;
    return st.x[0];
}

// The invalidation of host page `frame` on a thread of its own, paused at
// kCodeKilled (slot 0) while vCPU c2 runs `run` up to `point` at `page`
// (slot 1); c2 goes on once the invalidation has returned. Returns what
// c2's run returned.
template <class F>
uint64_t race(World& u, van_cpu* c2, uint64_t frame, TestPoint point, uint64_t page, F&& run) {
    arm(0, nullptr, TestPoint::kCodeKilled, frame);
    arm(1, c2, point, page);
    std::thread k([&] { van_engine_invalidate_code(u.g.e, reinterpret_cast<void*>(frame), 4096); });
    wait_arrived(0);  // generations raised, blocks killed; the engine mutex held
    uint64_t got = 0;
    std::thread b([&] { got = run(); });
    wait_arrived(1);  // c2 looked the page's unit up meanwhile
    release(0);
    k.join();  // the invalidation has returned
    release(1);
    b.join();
    return got;
}

}  // namespace

// A head translation whose lookup of the page's unit falls between the raise
// of the page's code generation and the rest of its invalidation: no unit of
// the old bytes (the frame cache's entry goes with the raise), so neither
// that run nor any later one runs the old code.
TEST(rgn_race_head) {
    World u(true);
    van_cpu* c2 = van_cpu_create(u.g.e);
    van_cpu_set_aspace(c2, u.g.as);
    CHECK_EQ(run_from(u.g.c, kA + 68, 0, 0, 1), 1u);  // A+68's head and the frame cache's entry
    CHECK_EQ(stats(u).rgn_enters, 1u);
    u.g.code(kA + 68, {addi(0, 0, 2)});  // new bytes: the unit matches no more
    Hooked h;
    const uint64_t during = race(u, c2, reinterpret_cast<uint64_t>(u.g.host(kA)), TestPoint::kTranslated, kA,
                                 [&] { return run_from(c2, kA + 68, 0, 0, 1); });
    CHECK(during == 1 || during == 2);  // entered before the invalidation returned: either
    CHECK_EQ(run_from(c2, kA + 68, 0, 0, 1), 2u);
    CHECK_EQ(run_from(u.g.c, kA + 68, 0, 0, 1), 2u);
    van_cpu_destroy(c2);
}

// The link resolver's lookup of the target page's unit in the same window:
// the link it patches after the invalidation leads to no unit of the old
// bytes.
TEST(rgn_race_link) {
    World u(true);
    van_cpu* c2 = van_cpu_create(u.g.e);
    van_cpu_set_aspace(c2, u.g.as);
    CHECK_EQ(run_from(u.g.c, kA + 64, 0, 0, 0), 107u);  // A+64's head, A's link to B resolved
    // B's binding goes and A's slot with it; B's frame-cache entry is made
    // again by a head at B+0, A's slot stays unresolved
    van_engine_invalidate_code(u.g.e, u.g.host(kB), 4096);
    CHECK_EQ(run_from(u.g.c, kB, 0, 0, 0), 107u);
    const uint64_t* slot = reinterpret_cast<const uint64_t*>(u.g.as->bindings.at(kA)) + VAN_RGN_BND_SLOTS / 8;
    CHECK_EQ(slot[0], reinterpret_cast<uint64_t>(&van::van_rgn_link_resolve));
    u.g.code(kB, {addi(0, 0, 50)});
    Hooked h;
    const uint64_t during = race(u, c2, reinterpret_cast<uint64_t>(u.g.host(kB)), TestPoint::kRgnLookedUp, kB,
                                 [&] { return run_from(c2, kA + 64, 0, 0, 0); });
    CHECK(during == 107 || during == 57);
    CHECK_EQ(run_from(c2, kA + 64, 0, 0, 0), 57u);
    CHECK_EQ(run_from(u.g.c, kA + 64, 0, 0, 0), 57u);
    van_cpu_destroy(c2);
}

// The indirect resolver's lookup in the same window: the native-table entry
// it makes after the invalidation leads to no unit of the old bytes.
TEST(rgn_race_indirect) {
    World u(true);
    van_cpu* c2 = van_cpu_create(u.g.e);
    van_cpu_set_aspace(c2, u.g.as);
    // B+72's head, its IC filled with C+16 (no unit covers it), C's frame-cache entry
    CHECK_EQ(run_from(u.g.c, kB + 72, 3, 4, 0, kC + 16), 4u);
    u.g.code(kC, {addi(0, 0, 40)});
    Hooked h;
    const uint64_t during = race(u, c2, reinterpret_cast<uint64_t>(u.g.host(kC)), TestPoint::kRgnLookedUp, kC,
                                 [&] { return run_from(c2, kB + 72, 3, 4, 0, kC); });
    CHECK(during == 8 || during == 44);
    CHECK_EQ(run_from(c2, kB + 72, 3, 4, 0, kC), 44u);
    CHECK_EQ(run_from(u.g.c, kB + 72, 3, 4, 0, kC), 44u);
    van_cpu_destroy(c2);
}

namespace {
struct Inval {
    van_engine* e;
    void* frame;
};
void invalidate(void* arg) {
    auto* x = static_cast<Inval*>(arg);
    van_engine_invalidate_code(x->e, x->frame, 4096);
}
}  // namespace

// A head translation that races with an invalidation of another frame of
// its code-generation bucket is made again without a head and runs once:
// the next run at that PC has its head.
TEST(rgn_race_head_retry) {
    World u(true);
    const uintptr_t frame = reinterpret_cast<uintptr_t>(u.g.host(kA));
    auto* pages = static_cast<uint8_t*>(std::aligned_alloc(4096, 4096 * van::kCodeGenBuckets));
    uint8_t* other = nullptr;
    for (size_t i = 0; i < van::kCodeGenBuckets; ++i) {
        uint8_t* p = pages + 4096 * i;
        if (van::code_bucket(reinterpret_cast<uintptr_t>(p)) == van::code_bucket(frame)) other = p;
    }
    CHECK(other != nullptr);
    Inval inv{u.g.e, other};
    Hooked h;
    arm(0, u.g.c, TestPoint::kCodeGenRead, kA, &invalidate, &inv);
    van_exit ex{};
    CHECK_EQ(run_from(u.g.c, kA + 16, 5, 0, 0, 0, 0, &ex), 5u);
    CHECK(arrived(0));  // the translation at A+16 raced
    CHECK_EQ(ex.pc, kA + 24);
    CHECK_EQ(stats(u).rgn_enters, 0u);
    for (int i = 0; i < 3; ++i) CHECK_EQ(run_from(u.g.c, kA + 16, 5, 0, 0), 5u);
    CHECK_EQ(stats(u).rgn_enters, 3u);
    std::free(pages);
}
#endif
