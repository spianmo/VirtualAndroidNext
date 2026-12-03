// SPDX-License-Identifier: GPL-2.0-or-later
//
// engine-unit-diff: generated units registered with the engine against the
// engine's gadgets alone, over the sequences of engine-native-diff's classes
// (its generators, compiled in from engine/tests/native_diff.cc). Per case
// and register map, one engine runs the gadgets and another has units for the
// case's code pages (made with van_codegen, placed in a MAP_JIT/mmap arena,
// registered); both start from the same register, flag, FP and memory state.
// X and V registers, SP, PC, NZCV, FPCR, FPSR, TPIDR_EL0, the data window, the
// exit kind, its PC and its record (fault address, access, ESR, instruction)
// must match. Besides engine-native-diff's classes: monitor (exclusive
// sequences beyond the retry loop: a store-exclusive without or after
// another, other sizes and addresses, plain accesses between) and spedge
// (SP and another base at a page edge, merged runs across it), pageend
// (instructions that are not idempotent falling through a page end of the
// code), vcall (unit_classes.h: V registers across guest calls), and the page
// memo of each bank (memo_banks: address spaces that map one VA to other
// memory, more spaces than banks, remaps, flushes of every kind, stores to a
// read-only page through warm slots). The provider clobbers the host V
// registers a callee may (vclobber.h), so unit code must load its held V
// registers again after every helper call. Runs per case:
//   - from the sequence start and from covered words inside it (every covered
//     word of a short sequence, a sample of a long one), TLBs warm, with the
//     case's budget and with an unlimited one (budget 0: a BUDGET exit is a
//     mismatch);
//   - in short budget slices with the vCPU's TLBs dropped between slices, so
//     unit code is left at its polls, entered again at the next word and
//     misses the TLB at its accesses;
//   - with each data page the run used made unreadable in turn (faults at
//     the accesses to it, in unit code where it covers them);
//   - with each data page the run wrote made read-only in turn (permission
//     faults at the stores to it, after loads from it).
// A run that hits the instruction budget on the gadgets is not compared.
//
//   engine_unit_diff [--cases N] [--seed S] [--class NAME] [--map pinned|state|both] [--verbose]
#define main native_diff_main
#include "../../tests/native_diff.cc"
#undef main

#include <map>
#include <memory>
#include <set>

#include "unit_classes.h"
#include "van/codegen.h"
#include "split_place.h"
#include "vclobber.h"

namespace {

constexpr uint64_t kSliceLimit = 200000;     // slices per sliced run
constexpr uint64_t kUnlimited = UINT64_MAX;  // "slice": one run with budget 0
constexpr uint64_t kSlicedMaxInsns = 200000;  // sliced runs only for cases this short

// The provider of the units engine and the reference: native_diff's, with an
// optional data page refused or read-only, a log of the data pages translated
// and of those written, and the host V registers clobbered as a callee may
// (vclobber.h).
uint64_t g_deny = 0, g_ro = 0;
std::set<uint64_t>* g_pages = nullptr;
std::set<uint64_t>* g_wpages = nullptr;
int provider2(void* ctx, uint64_t va, uint32_t access, van_page* out) {
    van_test::clobber_host_v();
    if (g_deny && va == g_deny) return -1;
    const uint64_t win = reinterpret_cast<uint64_t>(g_win);
    if (g_pages && va >= win && va < win + kWin) g_pages->insert(va);
    if (g_wpages && (access & VAN_ACCESS_WRITE) && va >= win && va < win + kWin) g_wpages->insert(va);
    const int rc = provider(ctx, va, access, out);
    if (rc == 0 && g_ro && va == g_ro) out->prot &= ~uint32_t(VAN_PROT_WRITE);
    return rc;
}

struct Eng {
    van_engine* e = nullptr;
    van_aspace* as = nullptr;
    van_cpu* cpu = nullptr;
    van_jit_arena* arena = nullptr;
    std::vector<van_codegen_unit*> units;
    std::map<uint64_t, van_codegen_unit*> page_unit;
    Eng() {
        e = van_engine_create(nullptr);
        static const van_mmu_ops ops{&provider2};
        as = van_aspace_create(e, &ops, nullptr);
        cpu = van_cpu_create(e);
        van_cpu_set_aspace(cpu, as);
    }
    ~Eng() {
        van_engine_destroy(e);
        for (van_codegen_unit* u : units) van_codegen_free(u);
        van_jit_arena_destroy(arena);
    }
    Eng(const Eng&) = delete;
    Eng& operator=(const Eng&) = delete;
};

struct Outcome {
    van_cpu_state st;
    van_exit ex{};
    uint32_t kind = 0;
    bool finished = true;
    std::vector<uint8_t> mem;
};

struct Totals {
    uint64_t cases = 0, runs = 0, skipped = 0, mismatches = 0, units = 0, covered = 0, reached = 0;
    uint64_t hot = 0, cold = 0, rare = 0, gen_errors = 0;
    van_stats st{};
    void add(const van_stats& s) {
        st.rgn_enters += s.rgn_enters;
        st.rgn_exits += s.rgn_exits;
        st.rgn_steps += s.rgn_steps;
        st.rgn_polls += s.rgn_polls;
        st.rgn_indirect += s.rgn_indirect;
        st.rgn_syscalls += s.rgn_syscalls;
        st.rgn_resolves += s.rgn_resolves;
        st.rgn_fills += s.rgn_fills;
        st.rgn_frames_matched += s.rgn_frames_matched;
    }
};

const char* g_cls = "";
bool g_dump = false;

uint32_t run_once(van_cpu* cpu, van_cpu_state* st, uint64_t budget, van_exit* ex) {
    uint32_t kind = van_run(cpu, st, budget, ex);
    while (kind == VAN_EXIT_SYSCALL && !std::strcmp(g_cls, "svc") && st->x[8] == kLinuxGetpid) {
        st->x[0] = uint64_t(getpid());
        kind = van_run(cpu, st, budget, ex);
    }
    return kind;
}

Outcome run(Eng& g, const van_cpu_state& init, const std::vector<uint8_t>& mem0, uint64_t slice) {
    Outcome o;
    o.st = init;
    std::memcpy(g_ewin, mem0.data(), kWin);
    van_aspace_invalidate_all(g.as);
    if (!slice || slice == kUnlimited) {
        // an unlimited budget never ends a run: BUDGET then is a mismatch
        o.kind = run_once(g.cpu, &o.st, slice ? 0 : kEngineBudget, &o.ex);
        o.finished = slice || o.kind != VAN_EXIT_BUDGET;
    } else {
        o.finished = false;
        for (uint64_t n = 0; n < kSliceLimit; ++n) {
            van_cpu_flush_tlb(g.cpu);
            o.kind = run_once(g.cpu, &o.st, slice, &o.ex);
            if (o.kind != VAN_EXIT_BUDGET) {
                o.finished = true;
                break;
            }
        }
    }
    o.mem.assign(g_ewin, g_ewin + kWin);
    return o;
}

std::string compare(const Outcome& a, const Outcome& b) {
    char buf[256];
    if (!b.finished) {
        std::snprintf(buf, sizeof buf, "the gadgets finished (exit %u at %" PRIx64 "), the units did not (pc %" PRIx64 ")",
                      a.kind, a.ex.pc, b.st.pc);
        return buf;
    }
    if (a.kind != b.kind || a.ex.pc != b.ex.pc) {
        std::snprintf(buf, sizeof buf, "exit: gadgets %u at %" PRIx64 ", units %u at %" PRIx64, a.kind, a.ex.pc, b.kind,
                      b.ex.pc);
        return buf;
    }
    if (a.ex.fault_addr != b.ex.fault_addr || a.ex.access != b.ex.access || a.ex.fault != b.ex.fault ||
        a.ex.esr != b.ex.esr || a.ex.insn != b.ex.insn || a.ex.flags != b.ex.flags) {
        std::snprintf(buf, sizeof buf, "exit record: fault %" PRIx64 "/%" PRIx64 " esr %" PRIx64 "/%" PRIx64
                      " insn %08x/%08x", a.ex.fault_addr, b.ex.fault_addr, a.ex.esr, b.ex.esr, a.ex.insn, b.ex.insn);
        return buf;
    }
    for (int i = 0; i < 31; ++i)
        if (a.st.x[i] != b.st.x[i]) {
            std::snprintf(buf, sizeof buf, "x%d: gadgets %016" PRIx64 " units %016" PRIx64, i, a.st.x[i], b.st.x[i]);
            return buf;
        }
    if (a.st.sp != b.st.sp) {
        std::snprintf(buf, sizeof buf, "sp: gadgets %016" PRIx64 " units %016" PRIx64, a.st.sp, b.st.sp);
        return buf;
    }
    if (a.st.pc != b.st.pc) return "pc differs";
    if ((a.st.pstate & 0xf0000000u) != (b.st.pstate & 0xf0000000u)) {
        std::snprintf(buf, sizeof buf, "nzcv: gadgets %" PRIx64 " units %" PRIx64, a.st.pstate, b.st.pstate);
        return buf;
    }
    for (int i = 0; i < 32; ++i)
        if (std::memcmp(a.st.v[i], b.st.v[i], 16)) {
            std::snprintf(buf, sizeof buf, "v%d differs", i);
            return buf;
        }
    if (a.st.fpcr != b.st.fpcr || a.st.fpsr != b.st.fpsr) {
        std::snprintf(buf, sizeof buf, "fpcr/fpsr: gadgets %x/%x units %x/%x", a.st.fpcr, a.st.fpsr, b.st.fpcr,
                      b.st.fpsr);
        return buf;
    }
    if (a.st.tpidr_el0 != b.st.tpidr_el0) return "tpidr_el0 differs";
    if (a.mem != b.mem) {
        for (size_t i = 0; i < kWin; ++i)
            if (a.mem[i] != b.mem[i]) {
                std::snprintf(buf, sizeof buf, "memory at window+0x%zx: gadgets %02x units %02x", i, a.mem[i], b.mem[i]);
                return buf;
            }
    }
    return {};
}


// ---- classes of this test (no native oracle needed: the gadgets are it) ----

// Exclusive sequences beyond the retry loop: a store-exclusive without a
// load-exclusive, two in a row, a load-exclusive replaced by another, a plain
// store or load between them, CLREX, sizes that differ, other addresses.
void gen_monitor(Gen& g, int n) {
    using namespace a64;
    Mem m;
    setup_atomic_bases(g, m, false);
    for (int i = 0; i < n && g.c.seq.size() < 400; ++i) {
        const uint32_t size = uint32_t(g.r.below(4));
        const uint32_t rn = g.r.chance(70) ? m.bases[0] : atomic_addr(g, m, 3, false);
        const uint32_t t = g.reg_not({rn, m.index}, false), s = g.reg_not({rn, m.index, t}, false);
        switch (g.r.below(9)) {
        case 0: g.put(ldxr(size, t, rn, g.r.chance(50))); break;
        case 1: g.put(stxr(size, s, t, rn, g.r.chance(50))); break;
        case 2: g.put(clrex()); break;
        case 3: g.put(str_u(3, t, rn, 0)); break;
        case 4: g.put(ldr_u(3, t, rn, 0)); break;
        case 5:
            g.put(ldxr(size, t, rn, false));
            g.put(stxr(size, s, t, rn, false));
            g.put(stxr(size, s, t, rn, false));  // the monitor is open again: fails
            break;
        case 6:
            g.put(ldxr(size, t, rn, false));
            g.put(ldxr(size ^ 1, t, rn, false));
            g.put(stxr(size, s, t, rn, false));  // another size: fails
            break;
        case 7: g.put(addi(t, t, uint32_t(g.r.below(4096)))); break;
        default:
            g.put(ldxr(size, t, rn, false));
            g.put(str_u(size, t, rn, 0));          // the same value back (ABA: the engine succeeds)
            g.put(stxr(size, s, t, rn, true));
            break;
        }
    }
}

// Runs of accesses with one base (merged probes) whose window holds a page
// edge, every page mapped: the window's probe is refused (it crosses), and the
// members go one by one in region code, so these runs leave through no X2
// before the case's end (checked: one step without a refused page).
void gen_edgerun(Gen& g, int n) {
    using namespace a64;
    Mem m;
    setup_bases(g, m, false);
    const uint64_t page = g.win + 4096 * (2 + g.r.below(kWin / 4096 - 4));
    g.c.init.sp = page - 64;
    const uint32_t b = m.bases[1];
    const int32_t below = 8 * int32_t(g.r.below(4));
    g.c.init.x[b] = page - 64 - uint64_t(below);
    for (int i = 0; i < n && g.c.seq.size() < 400; ++i) {
        const uint32_t rn = g.r.chance(50) ? 31 : b;
        const int32_t edge = rn == 31 ? 64 : 64 + below;  // the page edge's offset from the base
        const uint32_t t = g.reg_not({b, m.index}, false), t2 = g.reg_not({b, m.index, t}, false);
        const int nk = int(g.r.range(2, 6));
        const int32_t lo = edge - 8 * int32_t(g.r.range(1, nk));
        const bool store = g.r.chance(50);
        for (int k = 0; k < nk; ++k) {
            const int32_t off = lo + 8 * k;
            if (g.r.chance(30) && k + 1 < nk && !(off < edge && edge < off + 16)) {
                g.put(store ? stp_x(t, t2, rn, off) : ldp_x(t, t2, rn, off));
                ++k;
            } else {
                g.put(store ? stur(3, t, rn, off) : ldur(3, t, rn, off));
            }
            // data processing between members: a run holds it when it uses
            // no scratch and leaves the base alone
            if (g.r.chance(25) && k + 1 < nk) g.put(addr(t2, t2, t));
        }
        g.put(addr(t, t, t2));
    }
}

// SP and other bases at page edges: single and pair accesses, pre- and
// post-index, runs of accesses with one base (merged probes) that straddle
// the edge, so the access, the window and the probe of each side meet.
void gen_spedge(Gen& g, int n) {
    using namespace a64;
    Mem m;
    setup_bases(g, m, false);
    const uint64_t page = g.win + 4096 * (2 + g.r.below(kWin / 4096 - 4));
    g.c.init.sp = page + 16 * uint64_t(g.r.range(-12, 12));
    const uint32_t b = m.bases[1];
    g.c.init.x[b] = page + uint64_t(int64_t(g.r.range(-64, 64)));
    for (int i = 0; i < n && g.c.seq.size() < 400; ++i) {
        const uint32_t rn = g.r.chance(60) ? 31 : b;
        const uint32_t t = g.reg_not({b, m.index}, false), t2 = g.reg_not({b, m.index, t}, false);
        const int32_t off8 = int32_t(g.r.range(-32, 31)) * 8;
        switch (g.r.below(8)) {
        case 0: g.put(ldur(3, t, rn, int32_t(g.r.range(-256, 255)))); break;
        case 1: g.put(stur(uint32_t(g.r.below(4)), t, rn, int32_t(g.r.range(-256, 255)))); break;
        case 2: g.put(ldp_x(t, t2, rn, off8)); break;
        case 3: g.put(stp_x(t, t2, rn, off8)); break;
        case 4:  // a run with one base
            for (int k = 0, nk = int(g.r.range(2, 6)); k < nk; ++k)
                g.put(g.r.chance(50) ? ldur(3, t, rn, int32_t(g.r.range(-64, 63)) * 4) : ldp_x(t, t2, rn, off8));
            break;
        case 5:
            for (int k = 0, nk = int(g.r.range(2, 6)); k < nk; ++k)
                g.put(g.r.chance(50) ? stur(2, t, rn, int32_t(g.r.range(-64, 63)) * 4) : stp_x(t, t2, rn, off8));
            break;
        case 6:  // SP moved by a multiple of 16 (stays aligned), or the base by anything
            if (rn == 31) g.put(g.r.chance(50) ? subi(31, 31, 16 * uint32_t(g.r.below(8))) : addi(31, 31, 16 * uint32_t(g.r.below(8))));
            else g.put(addi(b, b, uint32_t(g.r.below(64))));
            break;
        default: g.put(addr(t, t, t2)); break;
        }
    }
}


// Instructions that are not idempotent (accumulating adds, stores of a
// changing value, loads into their own base) straddling a page end of the
// code: hints pad the sequence so that it falls through from one page's last
// word into the next page (a link with a poll), where polls of the sliced
// runs exit.
void gen_pageend(Gen& g, int n) {
    using namespace a64;
    Mem m;
    setup_bases(g, m, false);
    const uint64_t code = reinterpret_cast<uint64_t>(g_code);
    const uint64_t edge = code + 0x1000;
    const uint64_t at = edge - 4 * uint64_t(g.r.range(1, 6));
    while (g.pc() < at) g.put(nop());
    const uint32_t acc = g.reg_not({m.bases[0], m.index}, false);
    for (int i = 0; i < n && g.c.seq.size() < 1200; ++i) {
        switch (g.r.below(4)) {
        case 0: g.put(addi(acc, acc, 1)); break;
        case 1: g.put(str_u(3, acc, m.bases[0], 8 * uint32_t(g.r.below(8)))); break;
        case 2: g.put(addr(acc, acc, acc)); break;
        default: g.put(subsi(acc, acc, 3)); break;
        }
    }
}

// Units for the case's code pages, registered with g's engine.
bool make_units(Eng& g, uint32_t map, uint64_t seq_pc, uint64_t end_pc, Totals& t) {
    const uint64_t code = reinterpret_cast<uint64_t>(g_code);
    std::vector<van_unit> descs;
    // every unit's parts placed apart (split_place.h), the cold part first for every other page
    const size_t npages = size_t(((end_pc & ~0xfffull) - (seq_pc & ~0xfffull)) / 4096 + 1);
    g.arena = van_jit_arena_create(van::cg::test::split_arena_bytes(npages, VAN_RGN_MAX_CODE * 2));
    if (!g.arena) return false;
    for (uint64_t page = seq_pc & ~0xfffull; page <= (end_pc & ~0xfffull); page += 4096) {
        const uint16_t hint = page == (seq_pc & ~0xfffull) ? uint16_t((seq_pc & 0xfff) / 4) : 0;
        int err = 0;
        // the pinned map's units take their hints as every block start (as the
        // units tier): the code after the first transfer is rare, in the cold part
        const uint32_t layout = map == VAN_UNIT_MAP_PINNED ? VAN_CODEGEN_F_EVERY_START : 0;
        van_codegen_unit* u =
            van_codegen_generate(g_copy + (page - code), &hint, 1, map, VAN_CODEGEN_F_LINT | layout, &err);
        if (!u) {
            if (err == VAN_CODEGEN_E_EMPTY) continue;
            ++t.gen_errors;
            return false;
        }
        g.units.push_back(u);
        g.page_unit[page] = u;
        const van_codegen_stats* s = van_codegen_unit_stats(u);
        t.units++;
        t.covered += s->covered;
        t.reached += s->reached;
        t.hot += s->hot_words;
        t.cold += s->cold_words;
        t.rare += s->rare_words;
        van_unit d;
        if (!van::cg::test::place_apart(g.arena, u, (page >> 12) & 1, &d)) return false;
        const void* at = d.code;
        if (g_dump) {  // VAN_UNIT_DUMP: the unit's words and entries (for .local tools)
            std::fprintf(stderr, "unit va %" PRIx64 " at %p (%zu words)\n", page, at, van_codegen_code_size(u) / 4);
            const uint32_t* w = van_codegen_code(u);
            for (size_t k = 0; k < van_codegen_code_size(u) / 4; ++k)
                std::fprintf(stderr, "  %p: %08x\n", static_cast<const void*>(static_cast<const uint8_t*>(at) + 4 * k), w[k]);
            std::fprintf(stderr, "  hot part %zu bytes, cold part at %p\n", van_codegen_hot_size(u), d.cold);
            for (uint32_t i = 0; i < 1024; ++i)
                if (van_codegen_entry(u, i)) std::fprintf(stderr, "  entry word %u -> %u\n", i, van_codegen_entry(u, i));
        }
        descs.push_back(d);
    }
    if (van_jit_arena_seal(g.arena) != 0) return false;
    if (descs.empty()) return true;
    uint64_t handle = 0;
    const int rc = van_engine_register_units(g.e, descs.data(), descs.size(), &handle);
    if (rc != 0) {
        std::fprintf(stderr, "van_engine_register_units: %d\n", rc);
        ++t.gen_errors;
        return false;
    }
    return true;
}

// ---- the page memo across address spaces, remaps and flushes ----
//
// The memo below each TLB array belongs to its bank (one per address space a
// vCPU keeps), so it holds only what that bank's TLB held: two spaces mapping
// one VA to different memory, the space switched between runs, a page remapped
// with van_aspace_flush_tlb() and with the deferred flush and the vCPU's range
// flush, and a kept bank flushed while another space is selected; more spaces
// than the vCPU has banks (a bank evicted and reused); a flush of 64 pages or
// more (by the bank's log) and the same after the log overflowed (the whole
// bank); van_aspace_invalidate() while another space is selected and
// van_aspace_invalidate_all() while the space is deselected (the stale bank,
// dropped at its next selection) or another is selected. Every run must read
// and write the memory the selected space maps now (base register and SP).
// Then read-only pages: a store through a slot that is warm for writes, after
// a load put the read-only page in the read memo of the same slot, must raise
// a permission fault and leave the page alone (SP's slot and a base's).
struct MemoSpace {
    std::map<uint64_t, uint8_t*> pages;  // page VA -> host
    std::set<uint64_t> ro;               // pages mapped read-only
    uint64_t wide_lo = 0, wide_hi = 0;   // [lo, hi): every page maps to wide_page
    uint8_t* wide_page = nullptr;
};
int memo_provider(void* ctx, uint64_t va, uint32_t access, van_page* out) {
    van_test::clobber_host_v();
    auto* m = static_cast<MemoSpace*>(ctx);
    const uint64_t page = va & ~0xfffull;
    (void)access;
    if (page >= m->wide_lo && page < m->wide_hi) {
        out->host = m->wide_page;
        out->prot = VAN_PROT_READ | VAN_PROT_WRITE;
        return 0;
    }
    auto it = m->pages.find(page);
    if (it == m->pages.end()) return -1;
    out->host = it->second;
    out->prot = m->ro.count(page) ? VAN_PROT_READ | VAN_PROT_EXEC : VAN_PROT_READ | VAN_PROT_WRITE | VAN_PROT_EXEC;
    return 0;
}

int memo_banks(uint32_t map) {
    constexpr uint64_t kCode = 0x40000000, kLoop = 0x40001000, kData = 0x50000000, kWide = 0x60000000;
    constexpr uint64_t kRo = 0x70000000;  // kRo writable, kRo + 0x1000 read-only
    constexpr uint32_t kWideFills = 2100;  // more than the bank's fill log holds (2048)
    constexpr int kSpaces = 6;             // more than a vCPU's TLB banks (4)
    alignas(4096) static uint32_t code[1024];
    alignas(4096) static uint32_t loop[1024];
    alignas(4096) static uint8_t data[16][4096];
    alignas(4096) static uint8_t ro[2][4096];
    alignas(4096) static uint8_t wide[4096];
    for (uint32_t& w : code) w = 0xD4200000u;  // BRK #0
    for (uint32_t& w : loop) w = 0xD4200000u;
    // word 0: ldr x0, [x1]; ldr x2, [x1, #8]; str x3, [x1, #16]; ldr x4, [sp]; str x5, [sp, #8];
    //         add x1, x1, #0; ldr x6, [x1, #24]; brk #0
    const uint32_t seq[] = {0xF9400020u, 0xF9400422u, 0xF9000823u, 0xF94003E4u, 0xF90007E5u,
                            0x91000021u, 0xF9400C26u, 0xD4200000u};
    std::memcpy(code, seq, sizeof seq);
    // word 64: ldr x4, [sp]; str x5, [sp, #8]; brk #0 (SP's slot, always warm)
    const uint32_t ro_sp[] = {0xF94003E4u, 0xF90007E5u, 0xD4200000u};
    std::memcpy(code + 64, ro_sp, sizeof ro_sp);
    // word 128: str x3, [x1, #16]; add x1, x1, #2048 (twice: the next page, x1's slot);
    //           ldr x0, [x1]; ldr x2, [x1, #8]; str x6, [x1, #16]; brk #0
    const uint32_t ro_base[] = {0xF9000823u, 0x91200021u, 0x91200021u, 0xF9400020u, 0xF9400422u,
                                0xF9000826u, 0xD4200000u};
    std::memcpy(code + 128, ro_base, sizeof ro_base);
    // on gadgets (no unit): ldr x9, [x10]; add x10, x10, #1, lsl #12; subs x11, x11, #1; b.ne -3; brk #0
    const uint32_t wide_loop[] = {0xF9400149u, 0x9140054Au, 0xF100056Bu, 0x54FFFFA1u, 0xD4200000u};
    std::memcpy(loop, wide_loop, sizeof wide_loop);
    van_engine* e = van_engine_create(nullptr);
    static const van_mmu_ops ops{&memo_provider};
    MemoSpace sa, sb, sr, sn[kSpaces];
    sa.pages[kCode] = sb.pages[kCode] = sr.pages[kCode] = reinterpret_cast<uint8_t*>(code);
    sa.pages[kLoop] = reinterpret_cast<uint8_t*>(loop);
    sa.pages[kData] = data[0];
    sb.pages[kData] = data[1];
    sa.wide_lo = kWide;
    sa.wide_hi = kWide + 4096ull * kWideFills;
    sa.wide_page = wide;
    sr.pages[kRo] = ro[0];
    sr.pages[kRo + 0x1000] = ro[1];
    sr.ro.insert(kRo + 0x1000);
    van_aspace* as = van_aspace_create(e, &ops, &sa);
    van_aspace* bs = van_aspace_create(e, &ops, &sb);
    van_aspace* rs = van_aspace_create(e, &ops, &sr);
    van_aspace* ns[kSpaces];
    for (int i = 0; i < kSpaces; ++i) {
        sn[i].pages[kCode] = reinterpret_cast<uint8_t*>(code);
        sn[i].pages[kData] = data[4 + i];
        ns[i] = van_aspace_create(e, &ops, &sn[i]);
    }
    van_cpu* cpu = van_cpu_create(e);
    van_jit_arena* arena = van_jit_arena_create(1 << 20);
    int err = 0;
    const uint16_t hints[] = {0, 64, 128};
    van_codegen_unit* u = van_codegen_generate(code, hints, 3, map, VAN_CODEGEN_F_LINT, &err);
    int bad = 0, runs = 0;
    if (!u || !arena) {
        std::fprintf(stderr, "memo: generation failed (%d)\n", err);
        return 1;
    }
    void* at = van_jit_arena_place(arena, van_codegen_code(u), van_codegen_code_size(u));
    van_unit d;
    van_codegen_describe(u, at, &d);
    uint64_t handle = 0;
    if (!at || van_jit_arena_seal(arena) != 0 || van_engine_register_units(e, &d, 1, &handle) != 0) {
        std::fprintf(stderr, "memo: registration failed\n");
        return 1;
    }
    van_stats st0{};
    van_cpu_get_stats(cpu, &st0);
    auto stats = [&] {
        van_stats s{};
        van_cpu_get_stats(cpu, &s);
        return s;
    };
    auto fail = [&](const char* what) {
        ++bad;
        std::fprintf(stderr, "MISMATCH [memo] map %u %s\n", map, what);
    };
    auto fill = [&](uint8_t* page, int k) {
        for (int i = 0; i < 4096; i += 8) {
            const uint64_t v = 0x1000000000000000ull * uint64_t(k + 1) + uint64_t(i);
            std::memcpy(page + i, &v, 8);
        }
    };
    auto check = [&](van_aspace* s, int k, const char* what) {
        van_cpu_set_aspace(cpu, s);
        fill(data[k], k);
        van_cpu_state st;
        van_cpu_state_init(&st);
        st.pc = kCode;
        st.x[1] = kData + 0x100;
        st.x[3] = 0x3333000000000000ull + uint64_t(k);
        st.x[5] = 0x5555000000000000ull + uint64_t(k);
        st.sp = kData + 0x800;
        van_exit ex{};
        const uint32_t kind = van_run(cpu, &st, 0, &ex);
        ++runs;
        auto at8 = [&](uint32_t off) {
            uint64_t v;
            std::memcpy(&v, data[k] + off, 8);
            return v;
        };
        const bool ok = kind == VAN_EXIT_BREAKPOINT && st.x[0] == at8(0x100) && st.x[2] == at8(0x108) &&
                        at8(0x110) == st.x[3] && st.x[4] == at8(0x800) && at8(0x808) == st.x[5] &&
                        st.x[6] == at8(0x118);
        if (!ok) {
            ++bad;
            std::fprintf(stderr, "MISMATCH [memo] map %u %s: exit %u x0 %016" PRIx64 " want %016" PRIx64 " x4 %016" PRIx64
                         " want %016" PRIx64 "\n", map, what, kind, st.x[0], at8(0x100), st.x[4], at8(0x800));
        }
    };
    // whether slot 31 (SP's) of the selected bank's read memo holds page
    auto sp_slot_holds = [&](uint64_t page) { return cpu->bank->r[-int64_t(VAN_RGN_TLB_MEMO_SP) - 1].tag == page; };
    for (int round = 0; round < 3; ++round) {
        check(as, 0, "space A");
        check(bs, 1, "space B (same VA, other memory)");
    }
    // a remap of A's page while B is selected (A's bank kept), then in A
    sa.pages[kData] = data[2];
    van_aspace_flush_tlb(as, kData, 4096);
    check(as, 2, "space A after its page was remapped (flush)");
    check(bs, 1, "space B after A's flush");
    // the deferred flush and the vCPU's own range flush
    van_cpu_set_aspace(cpu, bs);
    sa.pages[kData] = data[3];
    van_aspace_flush_tlb_deferred(as, kData, 4096);
    van_cpu_flush_tlb_range(cpu, as, kData, 4096);
    check(as, 3, "space A after a deferred flush and the vCPU's range flush");
    // a flush of another page leaves the memo of this one (kept, and still right)
    van_aspace_flush_tlb(as, kData + 0x10000, 4096);
    if (!sp_slot_holds(kData)) fail("a flush of another page dropped SP's slot");
    check(as, 3, "space A after a flush of another page");
    van_cpu_flush_tlb(cpu);
    check(bs, 1, "space B after the vCPU's full flush");
    // more spaces than banks: each selection after the first round takes the
    // least recently used bank (emptied) from another space
    const uint64_t misses0 = stats().tlb_bank_misses;
    for (int round = 0; round < 2; ++round)
        for (int i = 0; i < kSpaces; ++i) check(ns[i], 4 + i, "a space of more than the banks (a reused bank)");
    check(as, 3, "space A after its bank was reused");
    check(bs, 1, "space B after its bank was reused");
    if (stats().tlb_bank_misses - misses0 < uint64_t(2 * kSpaces)) fail("the spaces did not evict banks");
    // a flush of 128 pages around a remapped page, by the bank's log
    check(as, 3, "space A before a large flush");
    const uint64_t flushes0 = stats().tlb_flushes;
    sa.pages[kData] = data[10];
    van_aspace_flush_tlb(as, kData - 0x20000, 0x80000);
    check(as, 10, "space A after a 128-page flush of its remapped page");
    if (stats().tlb_flushes != flushes0) fail("the 128-page flush emptied the whole bank");
    // the same after the bank's log overflowed: the whole bank
    van_cpu_set_aspace(cpu, as);
    {
        van_cpu_state st;
        van_cpu_state_init(&st);
        st.pc = kLoop;
        st.x[10] = kWide;
        st.x[11] = kWideFills;
        van_exit ex{};
        if (van_run(cpu, &st, 0, &ex) != VAN_EXIT_BREAKPOINT || st.x[11] != 0) fail("the loop over the wide range");
    }
    sa.pages[kData] = data[11];
    van_aspace_flush_tlb(as, kData - 0x20000, 0x80000);
    if (stats().tlb_flushes != flushes0 + 1) fail("the bank's log did not overflow");
    check(as, 11, "space A after a 128-page flush of a bank whose log overflowed");
    // van_aspace_invalidate() of the page while another space is selected
    check(bs, 1, "space B before A's invalidation");
    sa.pages[kData] = data[12];
    van_aspace_invalidate(as, kData, 4096);
    check(as, 12, "space A after an invalidation of its remapped page");
    // van_aspace_invalidate_all() while the space's bank is the vCPU's but no space is selected
    van_cpu_set_aspace(cpu, nullptr);
    sa.pages[kData] = data[13];
    van_aspace_invalidate_all(as);
    check(as, 13, "space A after invalidate_all while deselected (a stale bank)");
    // and while another space is selected
    check(bs, 1, "space B before A's invalidate_all");
    sa.pages[kData] = data[14];
    van_aspace_invalidate_all(as);
    check(as, 14, "space A after invalidate_all while B was selected");
    // read-only pages through warm slots
    auto check_ro = [&](uint64_t pc, uint64_t x1, uint64_t sp, uint64_t fault_pc, const char* what) {
        van_cpu_set_aspace(cpu, rs);
        fill(ro[0], 14);
        fill(ro[1], 15);
        uint8_t before[2][4096];
        std::memcpy(before, ro, sizeof before);
        van_cpu_state st;
        van_cpu_state_init(&st);
        st.pc = pc;
        st.x[1] = x1;
        st.x[3] = 0x3333;
        st.x[5] = 0x5555;
        st.x[6] = 0x6666;
        st.sp = sp;
        const uint64_t enters = stats().rgn_enters;
        van_exit ex{};
        const uint32_t kind = van_run(cpu, &st, 0, &ex);
        ++runs;
        uint8_t want[2][4096];
        std::memcpy(want, before, sizeof want);
        if (pc == kCode + 4 * 128) std::memcpy(want[0] + 0x110, &st.x[3], 8);  // the first store, writable
        const bool ok = kind == VAN_EXIT_PAGE_FAULT && ex.pc == fault_pc && ex.fault == VAN_FAULT_PERMISSION &&
                        (ex.access & VAN_ACCESS_WRITE) && !std::memcmp(ro, want, sizeof want) &&
                        stats().rgn_enters > enters;
        if (!ok) {
            ++bad;
            std::fprintf(stderr, "MISMATCH [memo] map %u %s: exit %u at %" PRIx64 " (want %u at %" PRIx64 ") fault %u, %s\n",
                         map, what, kind, ex.pc, unsigned(VAN_EXIT_PAGE_FAULT), fault_pc, ex.fault,
                         std::memcmp(ro, want, sizeof want) ? "the read-only page was written" : "memory right");
        }
    };
    for (int round = 0; round < 2; ++round) {
        check_ro(kCode + 4 * 64, 0, kRo + 0x1800, kCode + 4 * 64 + 4, "a store through SP's slot to a read-only page");
        check_ro(kCode + 4 * 128, kRo + 0x100, kRo + 0x800, kCode + 4 * 128 + 20,
                 "a store through a base's warm slot to a read-only page");
    }
    van_stats st1 = stats();
    if (st1.rgn_enters == st0.rgn_enters) {
        ++bad;
        std::fprintf(stderr, "memo: unit code never entered\n");
    }
    std::printf("memo         map %u runs %d enters %" PRIu64 " fills %" PRIu64 " mismatches %d\n", map, runs,
                st1.rgn_enters - st0.rgn_enters, st1.rgn_fills - st0.rgn_fills, bad);
    van_engine_destroy(e);
    van_codegen_free(u);
    van_jit_arena_destroy(arena);
    return bad;
}

}  // namespace

int main(int argc, char** argv) {
    uint64_t ncases = 200, seed = 1;
    const char* only = nullptr;
    const char* maps = "both";
    bool verbose = false;
    uint64_t only_case = 0;  // --only N: compare only case N (1-based) of each class
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--cases") && i + 1 < argc) ncases = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--seed") && i + 1 < argc) seed = std::strtoull(argv[++i], nullptr, 0);
        else if (!std::strcmp(argv[i], "--class") && i + 1 < argc) only = argv[++i];
        else if (!std::strcmp(argv[i], "--map") && i + 1 < argc) maps = argv[++i];
        else if (!std::strcmp(argv[i], "--verbose")) verbose = true;
        else if (!std::strcmp(argv[i], "--only") && i + 1 < argc) only_case = std::strtoull(argv[++i], nullptr, 0);
        else {
            std::fprintf(stderr, "usage: %s [--cases N] [--seed S] [--class NAME] [--map pinned|state|both] [--verbose]\n",
                         argv[0]);
            return 2;
        }
    }
    g_seed = seed;
    std::setvbuf(stdout, nullptr, _IOLBF, 0);
    if (!host_init()) {
        std::fprintf(stderr, "cannot map the test regions\n");
        return 1;
    }
    install_signals();
#if defined(__APPLE__)
    const bool host_linux = false;
#else
    const bool host_linux = true;
#endif
    struct Cls {
        const char* name;
        void (*gen)(Gen&);
    };
    static const Cls classes[] = {
        {"alu", [](Gen& g) { gen_alu(g, int(g.r.range(1, 32))); }},
        {"fuzz", [](Gen& g) { gen_fuzz(g, int(g.r.range(1, 16))); }},
        {"pcrel", [](Gen& g) { gen_pcrel(g, int(g.r.range(1, 12))); }},
        {"branch", [](Gen& g) { gen_branch(g, int(g.r.range(1, 24))); }},
        {"loop", [](Gen& g) { gen_loop(g, int(g.r.range(1, 12))); }},
        {"ldst", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 32)), false, false); }},
        {"fault", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 8)), true, false); }},
        {"align", [](Gen& g) { gen_ldst(g, int(g.r.range(1, 4)), false, true); }},
        {"sys", [](Gen& g) { gen_sys(g, int(g.r.range(1, 24)), false); }},
        {"sys_tpidr", [](Gen& g) { gen_sys(g, int(g.r.range(1, 24)), true); }},
        {"exc", [](Gen& g) { gen_exc(g, int(g.r.range(0, 8))); }},
        {"simd", [](Gen& g) { gen_simd(g, int(g.r.range(1, 24))); }},
        {"simd_ldst", [](Gen& g) { gen_vldst(g, int(g.r.range(1, 24)), false); }},
        {"simd_fault", [](Gen& g) { gen_vldst(g, int(g.r.range(1, 6)), true); }},
        {"atomic", [](Gen& g) { gen_atomic(g, int(g.r.range(1, 24)), false); }},
        {"atomic_fault", [](Gen& g) { gen_atomic(g, int(g.r.range(1, 6)), true); }},
        {"excl", [](Gen& g) { gen_excl(g, int(g.r.range(1, 12)), false); }},
        {"svc", [](Gen& g) { gen_svc(g, int(g.r.range(1, 16))); }},
        {"pairs", [](Gen& g) { gen_pairs(g, int(g.r.range(1, 12))); }},
        {"monitor", [](Gen& g) { gen_monitor(g, int(g.r.range(1, 24))); }},
        {"spedge", [](Gen& g) { gen_spedge(g, int(g.r.range(1, 24))); }},
        {"edgerun", [](Gen& g) { gen_edgerun(g, int(g.r.range(1, 8))); }},
        {"pageend", [](Gen& g) { gen_pageend(g, int(g.r.range(2, 16))); }},
        {"vcall", [](Gen& g) { gen_vcall(g, int(g.r.range(1, 12))); }},
    };
    std::vector<uint32_t> map_list;
    if (!std::strcmp(maps, "pinned") || !std::strcmp(maps, "both")) map_list.push_back(VAN_UNIT_MAP_PINNED);
    if (!std::strcmp(maps, "state") || !std::strcmp(maps, "both")) map_list.push_back(VAN_UNIT_MAP_STATE);
    Rng pool_rng(seed ^ 0x5eed);
    Eng ref;  // the gadgets
    int failed = 0;
    uint64_t all_mismatch = 0;
    if (!only || !std::strcmp(only, "memo"))
        for (uint32_t map : map_list) {
            const int m = memo_banks(map);
            all_mismatch += uint64_t(m);
            if (m) failed = 1;
        }
    for (const Cls& k : classes) {
        if (only && std::strcmp(only, k.name) != 0) continue;
        if (!host_linux && !std::strcmp(k.name, "svc")) continue;
        g_cls = !std::strcmp(k.name, "sys_tpidr") ? "sys" : k.name;
        Totals t;
        Rng r(seed * 1000003u + uint64_t(k.name[0]) * 31 + std::strlen(k.name) + 11);
        Rng mem_rng(seed * 77 + 3);
        Rng pick(seed * 13 + 9);
        for (uint64_t c = 0; c < ncases; ++c) {
            Gen g(r);
            k.gen(g);
            const size_t end = emit_case(g.c, pool_rng);
            const uint64_t seq_pc = reinterpret_cast<uint64_t>(g_code) + kSeqOff;
            const uint64_t end_pc = reinterpret_cast<uint64_t>(g_code) + end;
            std::vector<uint8_t> mem0(kWin);
            for (size_t i = 0; i < kWin; i += 8) {
                const uint64_t v = mem_rng.next();
                std::memcpy(mem0.data() + i, &v, 8);
            }
            van_cpu_state init;
            van_cpu_state_init(&init);
            for (int i = 0; i < 31; ++i) init.x[i] = g.c.init.x[i];
            init.sp = g.c.init.sp;
            init.pc = seq_pc;
            init.pstate = g.c.init.nzcv;
            init.fpcr = uint32_t(g.c.init.fpcr);
            init.fpsr = uint32_t(g.c.init.fpsr);
            init.tpidr_el0 = g.c.init.tpidr;
            init.tpidrro_el0 = mrs_tpidrro();
            std::memcpy(init.v, g.c.init.v, sizeof init.v);
            ++t.cases;
            if (only_case && c + 1 != only_case) continue;
            g_dump = only_case && std::getenv("VAN_UNIT_DUMP");
            for (uint32_t map : map_list) {
                Eng u;
                if (!make_units(u, map, seq_pc, end_pc, t)) {
                    std::fprintf(stderr, "GENERATION OR REGISTRATION FAILED [%s] case %" PRIu64 " map %u\n", k.name,
                                 c + 1, map);
                    dump(g.c, end);
                    failed = 1;
                    continue;
                }
                // starting words: the start and covered words of the sequence
                std::vector<uint64_t> starts{seq_pc};
                std::vector<uint64_t> cov;
                for (uint64_t p = seq_pc + 4; p < end_pc; p += 4) {
                    auto it = u.page_unit.find(p & ~0xfffull);
                    if (it != u.page_unit.end() && van_codegen_word_state(it->second, uint32_t((p & 0xfff) / 4)) == 2)
                        cov.push_back(p);
                }
                if (cov.size() <= 12) {
                    starts.insert(starts.end(), cov.begin(), cov.end());
                } else {
                    for (int s = 0; s < 6; ++s) starts.push_back(cov[pick.below(cov.size())]);
                }
                for (size_t si = 0; si < starts.size(); ++si) {
                    van_cpu_state s0 = init;
                    s0.pc = starts[si];
                    van_stats before{};
                    van_cpu_get_stats(ref.cpu, &before);
                    std::set<uint64_t> pages, wpages;
                    g_pages = si == 0 ? &pages : nullptr;
                    g_wpages = si == 0 ? &wpages : nullptr;
                    Outcome a;
                    if (sigsetjmp(g_jb_engine, 1) == 0) {
                        g_in_engine = 1;
                        a = run(ref, s0, mem0, 0);
                        g_in_engine = 0;
                    } else {
                        std::fprintf(stderr, "GADGET SIGNAL %d [%s] case %" PRIu64 "\n", int(g_engine_sig), k.name, c + 1);
                        return 1;
                    }
                    g_pages = nullptr;
                    g_wpages = nullptr;
                    van_stats after{};
                    van_cpu_get_stats(ref.cpu, &after);
                    if (!a.finished) {
                        ++t.skipped;
                        continue;
                    }
                    // the runs of this start: warm; sliced (short cases); each data page refused;
                    // each page written read-only (stores fault with a permission fault)
                    struct Var {
                        uint64_t slice, deny, ro;
                    };
                    std::vector<Var> vars{{0, 0, 0}, {kUnlimited, 0, 0}};
                    if ((si == 0 || si == 1) && after.insns_entered - before.insns_entered < kSlicedMaxInsns)
                        vars.push_back({1 + pick.below(16), 0, 0});
                    if (si == 0) {
                        int n = 0;
                        for (uint64_t p : pages)
                            if (n++ < 3) vars.push_back({0, p, 0});
                        n = 0;
                        for (uint64_t p : wpages)
                            if (n++ < 2) vars.push_back({0, 0, p});
                    }
                    for (const Var& v : vars) {
                        Outcome want = a;
                        if (v.deny || v.ro) {
                            g_deny = v.deny;
                            g_ro = v.ro;
                            want = run(ref, s0, mem0, 0);
                            g_deny = g_ro = 0;
                            if (!want.finished) continue;
                        }
                        g_deny = v.deny;
                        g_ro = v.ro;
                        Outcome b;
                        van_stats ub{}, ua{};
                        van_cpu_get_stats(u.cpu, &ub);
                        if (sigsetjmp(g_jb_engine, 1) == 0) {
                            g_in_engine = 1;
                            b = run(u, s0, mem0, v.slice);
                            g_in_engine = 0;
                        } else {
                            g_deny = g_ro = 0;
                            std::fprintf(stderr, "UNIT SIGNAL %d [%s] case %" PRIu64 " map %u start +0x%" PRIx64
                                         " slice %" PRIu64 " deny %" PRIx64 " ro %" PRIx64 " at host pc %" PRIx64
                                         " (seed %" PRIu64 ")\n",
                                         int(g_engine_sig), k.name, c + 1, map, starts[si] - seq_pc, v.slice, v.deny,
                                         v.ro, uint64_t(g_engine_sig_pc), seed);
                            dump(g.c, end);
                            return 1;
                        }
                        g_deny = g_ro = 0;
                        van_cpu_get_stats(u.cpu, &ua);
                        van_stats d{};
                        d.rgn_enters = ua.rgn_enters - ub.rgn_enters;
                        d.rgn_exits = ua.rgn_exits - ub.rgn_exits;
                        d.rgn_steps = ua.rgn_steps - ub.rgn_steps;
                        d.rgn_polls = ua.rgn_polls - ub.rgn_polls;
                        d.rgn_indirect = ua.rgn_indirect - ub.rgn_indirect;
                        d.rgn_syscalls = ua.rgn_syscalls - ub.rgn_syscalls;
                        d.rgn_resolves = ua.rgn_resolves - ub.rgn_resolves;
                        d.rgn_fills = ua.rgn_fills - ub.rgn_fills;
                        d.rgn_frames_matched = ua.rgn_frames_matched - ub.rgn_frames_matched;
                        t.add(d);
                        ++t.runs;
                        // the case's end is one step (its last word is not covered)
                        if (!std::strcmp(k.name, "edgerun") && !v.deny && !v.ro && d.rgn_steps > 1) {
                            ++t.mismatches;
                            std::fprintf(stderr, "STEP [edgerun] case %" PRIu64 " map %u start +0x%" PRIx64
                                         " slice %" PRIu64 ": %" PRIu64 " steps with every page mapped\n", c + 1, map,
                                         starts[si] - seq_pc, v.slice, d.rgn_steps);
                        }
                        const std::string why = compare(want, b);
                        if (!why.empty()) {
                            ++t.mismatches;
                            if (t.mismatches <= 5 || verbose) {
                                std::fprintf(stderr, "MISMATCH [%s] case %" PRIu64 " map %u start +0x%" PRIx64
                                             " slice %" PRIu64 " deny %" PRIx64 " ro %" PRIx64 " (seed %" PRIu64 "): %s\n",
                                             k.name, c + 1, map, starts[si] - seq_pc, v.slice, v.deny, v.ro, seed,
                                             why.c_str());
                                std::fprintf(stderr, "  sp %" PRIx64 " window %p\n", s0.sp, static_cast<void*>(g_win));
                                dump(g.c, end);
                            }
                        }
                    }
                }
            }
        }
        std::printf("%-12s cases %5" PRIu64 " runs %7" PRIu64 " skipped %4" PRIu64 " units %5" PRIu64
                    " covered %5.1f%% rare %6" PRIu64 " enters %7" PRIu64 " exits %6" PRIu64 " steps %6" PRIu64
                    " polls %6" PRIu64 " fills %6" PRIu64 " mismatches %" PRIu64 "\n",
                    k.name, t.cases, t.runs, t.skipped, t.units,
                    t.reached ? 100.0 * double(t.covered) / double(t.reached) : 0.0, t.rare, t.st.rgn_enters,
                    t.st.rgn_exits, t.st.rgn_steps, t.st.rgn_polls, t.st.rgn_fills, t.mismatches);
        all_mismatch += t.mismatches;
        if (t.mismatches || t.gen_errors) failed = 1;
        if (t.units && t.cases >= 20 && t.st.rgn_enters == 0) {
            std::fprintf(stderr, "%s: unit code never entered\n", k.name);
            failed = 1;
        }
    }
    std::printf("engine-unit-diff: %s (%" PRIu64 " mismatches)\n", failed ? "FAILED" : "ok", all_mismatch);
    return failed;
}
