// SPDX-License-Identifier: GPL-2.0-or-later
//
// Run loop, block cache, chaining, TLB fills, slow paths, invalidation and
// reclamation of killed blocks.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>

#include "internal.h"

using namespace van;

#if defined(VAN_ENGINE_TEST_HOOKS)
std::atomic<TestHook> van::test_hook{nullptr};
#endif

static_assert(offsetof(van_cpu_state, x) == VAN_ST_X0);
static_assert(offsetof(van_cpu_state, sp) == VAN_ST_SP);
static_assert(offsetof(van_cpu_state, pc) == VAN_ST_PC);
static_assert(offsetof(van_cpu_state, pstate) == VAN_ST_PSTATE);
static_assert(offsetof(van_cpu_state, zero_slot) == VAN_ST_ZERO);
static_assert(offsetof(van_cpu_state, sink_slot) == VAN_ST_SINK);
static_assert(offsetof(van_cpu_state, tpidr_el0) == VAN_ST_TPIDR);
static_assert(offsetof(van_cpu_state, tpidrro_el0) == VAN_ST_TPIDRRO);
static_assert(offsetof(van_cpu_state, fpcr) == VAN_ST_FPCR);
static_assert(offsetof(van_cpu_state, fpsr) == VAN_ST_FPSR);
static_assert(offsetof(van_cpu_state, v) == 0x200);
static_assert(VAN_ST_ZERO == VAN_SLOT_ZERO * 8 && VAN_ST_SINK == VAN_SLOT_SINK * 8);
static_assert(offsetof(van_cpu, a) == 0);
static_assert(offsetof(van_cpu_state, engine_reserved) == VAN_ST_MON_VA);
static_assert(offsetof(van_cpu_state, engine_reserved) + offsetof(Monitor, host) == VAN_ST_MON_HOST);
static_assert(offsetof(van_cpu_state, engine_reserved) + offsetof(Monitor, size) == VAN_ST_MON_SIZE);
static_assert(offsetof(van_cpu_state, engine_reserved) + offsetof(Monitor, val) == VAN_ST_MON_VAL);
static_assert(sizeof(Monitor) <= sizeof(van_cpu_state::engine_reserved));
static_assert(VAN_ST_V == offsetof(van_cpu_state, v));
static_assert(sizeof(van_cpu_state) == VAN_ST_SIZE);

namespace {

constexpr uint32_t kKnownPending = VAN_PENDING_IRQ | VAN_PENDING_STOP | VAN_PENDING_KICK;
constexpr size_t kTlbLogMax = 2048;
constexpr size_t kDefaultCacheBytes = size_t(256) << 20;
constexpr uint64_t kVaTop = 1ull << 56;  // untagged guest VAs are below this

inline uint64_t read_fpcr() {
    uint64_t v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    return v;
}
inline void write_fpcr(uint64_t v) { __asm__ volatile("msr fpcr, %0" ::"r"(v)); }
inline uint64_t read_fpsr() {
    uint64_t v;
    __asm__ volatile("mrs %0, fpsr" : "=r"(v));
    return v;
}
inline void write_fpsr(uint64_t v) { __asm__ volatile("msr fpsr, %0" ::"r"(v)); }

inline van_cpu* cpu_of(VcpuAsm* a) { return reinterpret_cast<van_cpu*>(a); }

// Cache key: the PC with the mode in bits 1:0 (a misaligned PC is never cached).
inline uint64_t block_key(uint64_t pc, uint64_t mode) { return pc | mode; }
inline uint64_t page_of(uint64_t pc) { return pc & kTagMask & kPageMask; }
// The indirect table's slot of a target (van_indirect computes the same):
// bits 2.. of the PC xor its bits 16.., so targets 64 KiB apart do not
// collide.
inline uint32_t itab_index(uint64_t pc) { return uint32_t((pc ^ (pc >> 14)) >> 2) & (VAN_ITAB_ENTRIES - 1); }

}  // namespace

void van::link_reset(Link* l) {
    if (l->target) {
        Block* t = l->target;
        if (l->in_prev) l->in_prev->in_next = l->in_next;
        else t->in_head = l->in_next;
        if (l->in_next) l->in_next->in_prev = l->in_prev;
        l->in_prev = l->in_next = nullptr;
        l->target = nullptr;
    }
    l->ninsn = 0;
    // an exit link to an exit block keeps its own unresolved gadget (mutex
    // held: its mode is read here, never by the run loop)
    store_pair(l, reinterpret_cast<uint64_t>(kGadgetAddr[link_mode(l) == kModeExit ? G_unresolved_x : G_unresolved]),
               reinterpret_cast<uint64_t>(&l->self));
}

void van::link_patch(Link* l, Block* t) {
    // Several vCPUs may leave through the same unresolved link before the
    // first one patches it: the later ones find it patched already.
    if (l->target == t) return;
    if (l->target) link_reset(l);
    l->target = t;
    l->in_prev = nullptr;
    l->in_next = t->in_head;
    if (t->in_head) t->in_head->in_prev = l;
    t->in_head = l;
    l->ninsn = t->ninsn;
    store_pair(l, reinterpret_cast<uint64_t>(t->self.gadget),
               reinterpret_cast<uint64_t>(t->self.op));
}

namespace {

// TLB entries are written with single 16-byte stores: a gadget's ldp never
// pairs a live tag with another page's addend.
inline void tlb_set(TlbEntry* t, uint64_t tag, uint64_t addend) {
    __asm__ volatile("stp %1, %2, [%0]" ::"r"(t), "r"(tag), "r"(addend) : "memory");
}

// The region ABI's page memo (VAN_RGN_TLB_MEMO_SLOTS entries) lies just
// below each TLB array: unit code caches the translations of the pages its
// base registers reach there, so it holds only what the TLB of the bank held
// and goes with every flush of the bank.
constexpr uint32_t kMemoSlots = VAN_RGN_TLB_MEMO_SLOTS;

TlbEntry* tlb_alloc() {
    auto* p = static_cast<TlbEntry*>(std::aligned_alloc(64, sizeof(TlbEntry) * (kMemoSlots + VAN_TLB_ENTRIES)));
    return p ? p + kMemoSlots : nullptr;
}

void tlb_free(TlbEntry* t) {
    if (t) std::free(t - kMemoSlots);
}

void memo_drop(TlbEntry* t) {
    for (uint32_t k = 1; k <= kMemoSlots; ++k) tlb_set(t - k, kInvalidTag, 0);
}

// The memo slots of pages first..last (page VAs).
void memo_drop_range(TlbEntry* t, uint64_t first, uint64_t last) {
    for (uint32_t k = 1; k <= kMemoSlots; ++k)
        if (t[-int64_t(k)].tag >= first && t[-int64_t(k)].tag <= last) tlb_set(t - k, kInvalidTag, 0);
}

void tlb_init(TlbEntry* t) {
    for (uint32_t i = 0; i < VAN_TLB_ENTRIES; ++i) tlb_set(&t[i], kInvalidTag, 0);
    memo_drop(t);
}

// The blocks of a host page (van_engine::frames) and of a guest page
// (van_aspace::pages) are vectors in which each block knows its index.
template <class K>
void insert_block(std::unordered_map<K, std::vector<Block*>>& m, K key, Block* b, uint32_t Block::*idx) {
    auto& v = m[key];
    b->*idx = uint32_t(v.size());
    v.push_back(b);
}
template <class K>
void erase_block(std::unordered_map<K, std::vector<Block*>>& m, K key, Block* b, uint32_t Block::*idx) {
    auto it = m.find(key);
    if (it == m.end()) return;
    auto& v = it->second;
    const uint32_t i = b->*idx;
    if (i >= v.size() || v[i] != b) std::abort();  // not where it was published
    v[i] = v.back();
    v[i]->*idx = i;
    v.pop_back();
    if (v.empty()) m.erase(it);
}

// Untagged guest pages [lo, hi) of an invalidation; 'all' when the range
// reaches the top of the address space from page 0.
struct PageRange {
    uint64_t lo, hi;
    bool all;
};
PageRange page_range(uint64_t va, uint64_t len) {
    const uint64_t ua = va & kTagMask;
    PageRange r{ua & kPageMask, 0, false};
    if (len >= kVaTop - ua) {
        r.hi = kVaTop;
        r.all = r.lo == 0;
    } else {
        r.hi = (ua + len + VAN_GUEST_PAGE_SIZE - 1) & kPageMask;
    }
    return r;
}

// The blocks whose PC lies in [r.lo, r.hi) (mutex held).
std::vector<Block*> blocks_in(van_aspace* as, const PageRange& r) {
    std::vector<Block*> out;
    if (((r.hi - r.lo) >> VAN_GUEST_PAGE_SHIFT) <= as->pages.size()) {
        for (uint64_t p = r.lo; p < r.hi; p += VAN_GUEST_PAGE_SIZE) {
            auto it = as->pages.find(p);
            if (it != as->pages.end()) out.insert(out.end(), it->second.begin(), it->second.end());
        }
    } else {
        for (auto& [p, v] : as->pages)
            if (p >= r.lo && p < r.hi) out.insert(out.end(), v.begin(), v.end());
    }
    return out;
}

void retire(van_engine* e, Block* b) {
    b->dead = true;
    b->retire_gen = retire_gen_next(e);
    e->dead.push_back(b);
    ndead_update(e);
}

// The tables a block map replaced (mutex held): retired like blocks, so
// that a vCPU probing one without the mutex finds it allocated.
template <class Map>
void retire_tables(van_engine* e, Map& m) {
    if (!m.has_retired()) return;
    std::vector<BlockTable*> v;
    m.take_retired(&v);
    const uint64_t g = retire_gen_next(e);
    for (BlockTable* t : v) e->dead_tables.push_back({g, t});
    ndead_update(e);
}

// Quiescent point of c (mutex held): c refers to no retired block from here
// on, except one retired after this call. The blocks it may free go to
// c->freeable, freed once the mutex is dropped.
void quiesce(van_cpu* c) {
    van_engine* e = c->e;
    c->running.store(true, std::memory_order_seq_cst);
    const uint64_t g = e->gen.load(std::memory_order_relaxed);
    if (c->qgen.load(std::memory_order_relaxed) != g) {
        ring_clear(e, &c->a);
        c->qgen.store(g, std::memory_order_seq_cst);
    }
    if (!e->dead.empty() || !e->dead_tables.empty()) free_dead(e, &c->freeable);
}

// The first block of a run without the mutex: c passes a quiescent point
// of its own (it marks itself running, then reads the retire generation,
// both sequentially consistent: a free that did not see it running freed
// only blocks retired before that read, which nothing it reaches from here
// refers to, and it drops its ring if the generation moved), then looks up
// the indirect table and the self link it holds as the gadgets do (their
// loads, not the mutex, order it after the block's publication). Fills
// *out and returns true for a live block at pc; false: enter through the
// dispatcher. The block stays allocated until c's next quiescent point.
struct FastEntry {
    uint64_t gadget, op, ninsn;
};
bool enter_cached(van_cpu* c, van_aspace* as, uint64_t pc, FastEntry* out) {
    van_engine* e = c->e;
    c->running.store(true, std::memory_order_seq_cst);
    const uint64_t g = e->gen.load(std::memory_order_seq_cst);
    if (c->qgen.load(std::memory_order_relaxed) != g) {
        ring_clear(e, &c->a);
        c->qgen.store(g, std::memory_order_seq_cst);
    }
    uint64_t tpc, tl;
    load_pair(&as->itab[itab_index(pc)], &tpc, &tl);
    if (tpc != pc) return false;
    // {gadget, op} and ninsn: the unresolved gadget and 0 once the block dies
    load_pair(reinterpret_cast<const void*>(tl), &out->gadget, &out->op);
    __asm__ volatile("ldr %0, [%1, #%c2]" : "=r"(out->ninsn) : "r"(tl), "i"(VAN_LK_NINSN) : "memory");
    return out->gadget != reinterpret_cast<uint64_t>(kGadgetAddr[G_unresolved]) && out->ninsn != 0;
}

// Every block of as (mutex held): the space's own indexes are emptied once
// instead of block by block, its block map before any block is retired (a
// vCPU that looks a block up without the mutex finds none of them once it
// has seen their retirement).
void kill_all(van_engine* e, van_aspace* as) {
    rgn_kill_range(e, as, 0, ~0ull);
    as->blocks.clear([e](Block* b) { kill_block(e, b, true); });
    as->pages.clear();
    retire_tables(e, as->blocks);
}

// Every block of an address space no vCPU has selected (mutex held), for
// the cache budget. Its blocks link only to each other and no vCPU reaches
// them but through the space's own block map and target table (a vCPU that
// selects the space again clears its ring) or as a copy source, so they
// are unpublished from those and the indexes of every space, then retired
// together with one generation; their links and self links are left as
// they are.
void evict_space(van_engine* e, van_aspace* as) {
    rgn_kill_range(e, as, 0, ~0ull);
    std::vector<Block*> v;
    v.reserve(as->live_blocks);
    as->blocks.clear([&](Block* b) {
        if (b->tmpl) {
            e->templates.erase(key_of_template(b));
            b->tmpl = false;
        }
        erase_block(e->frames, b->host_page, b, &Block::frame_idx);
        b->dead = true;
        e->live_bytes -= b->bytes;
        v.push_back(b);
    });
    as->pages.clear();
    itab_clear(e, as->itab);
    as->live_blocks = 0;
    e->blocks_invalidated.fetch_add(v.size(), std::memory_order_relaxed);
    const uint64_t g = retire_gen_next(e);
    for (Block* b : v) b->retire_gen = g;
    e->dead.insert(e->dead.end(), v.begin(), v.end());
    ndead_update(e);
    retire_tables(e, as->blocks);
}

// Publishes c's new block (mutex held). A cache over its budget first drops
// every translation of the address spaces used least recently, those no
// vCPU has selected first and c's own last, until the cache with the new
// block is at most three quarters of the budget.
void publish(van_cpu* c, van_aspace* as, Block* b) {
    van_engine* e = c->e;
    if (e->live_bytes + b->bytes > e->cfg.cache_bytes) {
        const size_t target = e->cfg.cache_bytes - e->cfg.cache_bytes / 4;
        auto selected = [e](const van_aspace* s) {
            for (const van_cpu* x : e->cpus)
                if (x->as.load(std::memory_order_relaxed) == s) return true;
            return false;
        };
        std::vector<van_aspace*> order(e->spaces.begin(), e->spaces.end());
        std::stable_sort(order.begin(), order.end(), [&](const van_aspace* x, const van_aspace* y) {
            const int kx = (x == as) * 2 + selected(x), ky = (y == as) * 2 + selected(y);
            return kx != ky ? kx < ky : x->last_used < y->last_used;
        });
        for (van_aspace* s : order) {
            if (e->live_bytes + b->bytes <= target) break;
            if (!s->live_blocks) continue;
            if (s != as && !selected(s)) evict_space(e, s);
            else kill_all(e, s);
            c->stats.cache_evictions++;
        }
    }
    // A head block enters its unit through the binding of its page in this
    // space, found or made now, before any vCPU can find the block.
    if (b->rgn_unit) rgn_attach(rgn_bind(e, c, as, page_of(b->pc), b->host_page, b->rgn_unit), b);
    as->blocks.insert(b);
    retire_tables(e, as->blocks);
    if (b->key == b->pc) {
        b->tmpl = e->templates.insert(b);
        retire_tables(e, e->templates);
    }
    insert_block(e->frames, b->host_page, b, &Block::frame_idx);
    insert_block(as->pages, page_of(b->pc), b, &Block::page_idx);
    as->live_blocks++;
    e->live_bytes += b->bytes;
    // Exits to blocks the space has already are patched now rather than
    // when first taken (each of those is a trip through the dispatcher).
    if (b->key != b->pc) return;
    for (uint32_t i = 0; i < b->nexits; ++i) {
        Link* l = b->exits[i];
        Block* t = as->blocks.find(l->target_pc);
        if (!t || t->verify || t->dead) continue;
        link_patch(l, t);
        c->stats.links_prepatched++;
    }
}

// A flushed page: until its blocks are verified, every way into them goes
// through the dispatcher.
void mark_verify(Block* b) {
    if (b->dead || b->verify) return;
    b->verify = true;
    while (b->in_head) link_reset(b->in_head);
    b->self.ninsn = 0;
    store_pair(&b->self, reinterpret_cast<uint64_t>(kGadgetAddr[G_unresolved]),
               reinterpret_cast<uint64_t>(&b->self.self));
}

// Asks the provider whether b's page still maps the same host page with
// execute permission; keeps the page's blocks that match and kills the
// others. Drops the mutex around the call.
void verify_page(van_cpu* c, EngineLock& lk, Block* b) {
    van_aspace* as = c->as.load(std::memory_order_relaxed);
    const uint64_t page = page_of(b->pc);
    const uint64_t fetch = b->pc & kPageMask;
    const uint64_t mg = as->map_gen.load(std::memory_order_acquire);
    lk.unlock();
    van_page pg{};
    const bool ok = as->ops.translate(as->ctx, fetch, VAN_ACCESS_EXEC, &pg) == 0 && pg.host &&
                    (pg.prot & VAN_PROT_EXEC);
    lk.lock();
    if (as->map_gen.load(std::memory_order_relaxed) != mg) return;  // flushed again: retry
    auto it = as->pages.find(page);
    if (it == as->pages.end()) return;
    std::vector<Block*> stale;
    for (Block* x : it->second) {
        if (!x->verify) continue;
        if (ok && x->host_page == reinterpret_cast<uintptr_t>(pg.host)) {
            x->verify = false;
            x->self.ninsn = x->ninsn;
            store_pair(&x->self, x->stream[0], reinterpret_cast<uint64_t>(&x->stream[1]));
        } else {
            stale.push_back(x);
        }
    }
    for (Block* x : stale) kill_block(c->e, x);
}

}  // namespace

// ---- TLB ----------------------------------------------------------------------------

namespace van {

// Empties a bank: the entries it filled, or all of them after its log
// overflowed.
void bank_flush(van_cpu* c, van_cpu::TlbBank& b) {
    if (b.overflow) {
        tlb_init(b.r);
        tlb_init(b.w);
        c->tlb_flushes.fetch_add(1, std::memory_order_relaxed);
    } else {
        for (uint32_t i : b.log) {
            tlb_set(&b.r[i], kInvalidTag, 0);
            tlb_set(&b.w[i], kInvalidTag, 0);
        }
        memo_drop(b.r);
        memo_drop(b.w);
    }
    rgn_spw_drop(&c->a);
    b.log.clear();
    b.overflow = false;
    b.stale.store(false, std::memory_order_relaxed);
}

void bank_flush_range(van_cpu* c, van_cpu::TlbBank& b, uint64_t va, uint64_t len) {
    if (len == 0) return;
    rgn_spw_drop(&c->a);
    const uint64_t first = va & kPageMask;
    const uint64_t last = (va + len - 1) & kPageMask;
    if (last < first || ((last - first) >> VAN_GUEST_PAGE_SHIFT) >= 64) {
        if (b.overflow || last < first) {
            bank_flush(c, b);
            return;
        }
        memo_drop_range(b.r, first, last);
        memo_drop_range(b.w, first, last);
        // a large range: the entries filled in it, by the log
        for (uint32_t i : b.log) {
            if (b.r[i].tag >= first && b.r[i].tag <= last) tlb_set(&b.r[i], kInvalidTag, 0);
            if (b.w[i].tag >= first && b.w[i].tag <= last) tlb_set(&b.w[i], kInvalidTag, 0);
        }
        return;
    }
    memo_drop_range(b.r, first, last);
    memo_drop_range(b.w, first, last);
    for (uint64_t p = first;; p += VAN_GUEST_PAGE_SIZE) {
        const uint32_t i = uint32_t(p >> VAN_GUEST_PAGE_SHIFT) & (VAN_TLB_ENTRIES - 1);
        if (b.r[i].tag == p) tlb_set(&b.r[i], kInvalidTag, 0);
        if (b.w[i].tag == p) tlb_set(&b.w[i], kInvalidTag, 0);
        if (p == last) break;
    }
}

void tlb_flush_all(van_cpu* c) {
    if (c->bank) bank_flush(c, *c->bank);
}

void tlb_flush_range(van_cpu* c, uint64_t va, uint64_t len) {
    if (c->bank) bank_flush_range(c, *c->bank, va, len);
}

// Every vCPU's bank of as, through f (mutex held).
template <class F>
void for_banks_of(van_engine* e, const van_aspace* as, F&& f) {
    for (van_cpu* c : e->cpus)
        for (van_cpu::TlbBank& b : c->banks)
            if (b.as == as) f(c, b);
}

// A flush of all of as (mutex held) drops the entries of every bank: the
// embedder may count on a switch dropping a space's entries, as for device
// memory unmapped without a page table change. A bank a vCPU has selected
// for another space (it may be running) is dropped by its owner at its next
// run or selection.
void flush_banks_for_all_of(van_engine* e, const van_aspace* as) {
    for (van_cpu* c : e->cpus)
        for (van_cpu::TlbBank& b : c->banks) {
            if (!b.as) continue;
            if (&b == c->bank && c->as.load(std::memory_order_relaxed) != as) b.stale.store(true, std::memory_order_release);
            else bank_flush(c, b);
        }
}

uint8_t* tlb_page(van_cpu* c, uint64_t page, uint32_t access, uint32_t* fault) {
    const uint32_t i = uint32_t(page >> VAN_GUEST_PAGE_SHIFT) & (VAN_TLB_ENTRIES - 1);
    TlbEntry* t = (access & VAN_ACCESS_WRITE) ? c->a.wtlb : c->a.rtlb;
    if (t[i].tag == page) return reinterpret_cast<uint8_t*>(page + t[i].addend);
    van_aspace* as = c->as.load(std::memory_order_relaxed);
    van_page pg{};
    if (!as || as->ops.translate(as->ctx, page, access, &pg) != 0 || !pg.host) {
        *fault = VAN_FAULT_TRANSLATION;
        return nullptr;
    }
    const uint32_t need = (access & VAN_ACCESS_WRITE) ? VAN_PROT_WRITE : VAN_PROT_READ;
    if (!(pg.prot & need)) {
        *fault = VAN_FAULT_PERMISSION;
        return nullptr;
    }
    const uint64_t addend = reinterpret_cast<uint64_t>(pg.host) - page;
    if (pg.prot & VAN_PROT_READ) tlb_set(&c->a.rtlb[i], page, addend);
    if (pg.prot & VAN_PROT_WRITE) tlb_set(&c->a.wtlb[i], page, addend);
    van_cpu::TlbBank& b = *c->bank;
    if (b.log.size() < kTlbLogMax) b.log.push_back(i);
    else b.overflow = true;
    c->stats.tlb_fills++;
    return static_cast<uint8_t*>(pg.host);
}

// ---- block cache and invalidation ------------------------------------------------------

// Entries are cleared with 16-byte stores: a concurrent reader must never
// pair a live PC with the sentinel link.
void ring_clear(van_engine* e, VcpuAsm* a) {
    for (auto& r : a->ring) store_pair(&r, ~0ull, reinterpret_cast<uint64_t>(&e->sentinel));
    a->ring_top = 0;
    rgn_ring_clear(e, a);
}

uint64_t retire_gen_next(van_engine* e) { return e->gen.fetch_add(1, std::memory_order_seq_cst) + 1; }

void ndead_update(van_engine* e) {
    e->ndead.store(e->dead.size() + e->dead_tables.size() + e->rgn_dead.size(), std::memory_order_seq_cst);
}

void itab_clear(van_engine* e, PcLink* itab) {
    for (uint32_t i = 0; i < VAN_ITAB_ENTRIES; ++i)
        store_pair(&itab[i], 1, reinterpret_cast<uint64_t>(&e->sentinel));
}

bool kill_block(van_engine* e, Block* b, bool whole_space) {
    if (b->dead) return false;
    van_aspace* as = b->as;
    rgn_detach(b);
    if (!whole_space) {
        as->blocks.erase(b->key);
        erase_block(as->pages, page_of(b->pc), b, &Block::page_idx);
    }
    if (b->tmpl) {
        e->templates.erase(key_of_template(b));
        b->tmpl = false;
    }
    erase_block(e->frames, b->host_page, b, &Block::frame_idx);
    for (uint32_t i = 0; i < b->nexits; ++i) link_reset(b->exits[i]);
    while (b->in_head) link_reset(b->in_head);
    b->self.ninsn = 0;
    store_pair(&b->self, reinterpret_cast<uint64_t>(kGadgetAddr[G_unresolved]),
               reinterpret_cast<uint64_t>(&b->self.self));
    // The table holds a block only at the slot of its own PC.
    PcLink& t = as->itab[itab_index(b->pc)];
    if (t.link == &b->self) store_pair(&t, 1, reinterpret_cast<uint64_t>(&e->sentinel));
    as->live_blocks--;
    e->live_bytes -= b->bytes;
    if (!as->destroying) e->blocks_invalidated.fetch_add(1, std::memory_order_relaxed);
    for (van_cpu* c : e->cpus)
        if (c->as.load(std::memory_order_relaxed) == as) c->blocks_invalidated.fetch_add(1, std::memory_order_relaxed);
    retire(e, b);
    return true;
}

void free_dead(van_engine* e, Freeable* out) {
    uint64_t safe = UINT64_MAX;
    for (van_cpu* c : e->cpus)
        if (c->running.load(std::memory_order_seq_cst))
            safe = std::min(safe, c->qgen.load(std::memory_order_seq_cst));
    size_t n = 0;
    for (; n < e->dead.size() && e->dead[n]->retire_gen <= safe; ++n) {
        if (out) out->blocks.push_back(e->dead[n]);
        else free_block(e->dead[n]);
    }
    if (n) e->dead.erase(e->dead.begin(), e->dead.begin() + long(n));
    size_t m = 0;
    for (; m < e->dead_tables.size() && e->dead_tables[m].first <= safe; ++m) {
        if (out) out->tables.push_back(e->dead_tables[m].second);
        else BlockTable::destroy(e->dead_tables[m].second);
    }
    if (m) e->dead_tables.erase(e->dead_tables.begin(), e->dead_tables.begin() + long(m));
    size_t k = 0;
    for (; k < e->rgn_dead.size() && e->rgn_dead[k]->retire_gen <= safe; ++k) {
        if (out) out->bindings.push_back(e->rgn_dead[k]);
        else free_binding(e->rgn_dead[k]);
    }
    if (k) e->rgn_dead.erase(e->rgn_dead.begin(), e->rgn_dead.begin() + long(k));
    ndead_update(e);
}

void kill_code_host(van_engine* e, uintptr_t host, size_t len) {
    if (len == 0) return;
    const uintptr_t pmask = ~uintptr_t(VAN_GUEST_PAGE_SIZE - 1);
    const uintptr_t first = host & pmask;
    const uintptr_t last = (len - 1 > UINTPTR_MAX - host ? UINTPTR_MAX : host + len - 1) & pmask;
    const uintptr_t npages = ((last - first) >> VAN_GUEST_PAGE_SHIFT) + 1;
    {
        // Translations being made without the mutex from these pages must not
        // be cached (acquire() checks the generation of their bucket). The
        // frame cache's entries of these pages go in the same hold of aux_mu:
        // a match made after the raised generation is read reads the page.
        std::lock_guard<std::mutex> aux(e->aux_mu);
        if (npages >= kCodeGenBuckets) {
            for (auto& g : e->code_gen) g.fetch_add(1, std::memory_order_release);
        } else {
            for (uintptr_t p = first;; p += VAN_GUEST_PAGE_SIZE) {
                e->code_gen[code_bucket(p)].fetch_add(1, std::memory_order_release);
                if (p == last) break;
            }
        }
        rgn_forget_frames(e, first, last);
    }
    std::vector<Block*> victims;
    if (npages <= e->frames.size()) {
        for (uintptr_t p = first;; p += VAN_GUEST_PAGE_SIZE) {
            auto it = e->frames.find(p);
            if (it != e->frames.end()) victims.insert(victims.end(), it->second.begin(), it->second.end());
            if (p == last) break;
        }
    } else {
        for (auto& [p, v] : e->frames)
            if (p >= first && p <= last) victims.insert(victims.end(), v.begin(), v.end());
    }
    for (Block* b : victims) kill_block(e, b);
    VAN_TEST_POINT(kCodeKilled, nullptr, first);
    rgn_kill_frames(e, first, last);
}

void drop_code_range(van_aspace* as, uint64_t va, uint64_t len) {
    van_engine* e = as->e;
    const PageRange r = page_range(va, len);
    std::lock_guard<EngineMutex> lock(e->mu);
    as->map_gen.fetch_add(1, std::memory_order_release);
    if (r.all) {
        kill_all(e, as);
    } else {
        rgn_kill_range(e, as, r.lo, r.hi);
        for (Block* b : blocks_in(as, r)) kill_block(e, b);
    }
    free_dead(e);
}

void drop_precompiled(van_engine* e, const PreReg* r) {
    std::lock_guard<EngineMutex> lock(e->mu);
    std::vector<Block*> victims;
    for (van_aspace* as : e->spaces)
        as->blocks.for_each([&](uint64_t, Block* b) {
            if (b->pre == r) victims.push_back(b);
        });
    for (Block* b : victims) kill_block(e, b);
    free_dead(e);
}

void out_of_memory(const char* what) {
    std::fprintf(stderr, "van engine: out of memory (%s)\n", what);
    std::abort();
}

}  // namespace van

namespace {

// Whether neither address space declares files (their blocks then share
// profile entries by content alone).
bool no_files(van_engine* e, const van_aspace* a, const van_aspace* b) {
    std::lock_guard<std::mutex> lock(e->aux_mu);
    return a->files.empty() && b->files.empty();
}

// The self link of a live block that is not waiting for verification
// (read as the gadgets read it: the unresolved gadget and 0 once it dies
// or a TLB flush marks it).
bool self_live(const Block* b) {
    uint64_t gadget, op, ninsn;
    load_pair(&b->self, &gadget, &op);
    __asm__ volatile("ldr %0, [%1, #%c2]" : "=r"(ninsn) : "r"(&b->self), "i"(VAN_LK_NINSN) : "memory");
    return gadget != reinterpret_cast<uint64_t>(kGadgetAddr[G_unresolved]) && ninsn != 0;
}

// A quiescent point of c without the mutex at the start of a run, where c
// refers to no block yet (enter_cached() explains the ordering).
void quiesce_unlocked(van_cpu* c) {
    van_engine* e = c->e;
    c->running.store(true, std::memory_order_seq_cst);
    const uint64_t g = e->gen.load(std::memory_order_seq_cst);
    if (c->qgen.load(std::memory_order_relaxed) != g) {
        ring_clear(e, &c->a);
        c->qgen.store(g, std::memory_order_seq_cst);
    }
}

// Whether select_block enters the block in the indirect table: never, always
// (an indirect branch's target), or when it was cached already (a run's
// first block: a PC entered again, such as the one after a system call).
enum class Table { kNo, kYes, kIfCached };

// The link that led to the dispatcher, if it is one to patch (mutex held):
// links owned by live blocks; self links and the sentinel only redirect
// one transition.
bool patchable(const Link* via) {
    if (!via) return false;
    if (const Binding* bd = link_binding(via)) return !rgn_binding_dead(bd);
    return via->owner && !via->owner->dead && via != &via->owner->self;
}

// The gadget table entry for a block (mutex held), and the native table's
// for a head block.
void table_enter(van_cpu* c, Block* b, uint64_t pc) {
    store_pair(&c->as.load(std::memory_order_relaxed)->itab[itab_index(pc)], pc,
               reinterpret_cast<uint64_t>(&b->self));
    if (b->rgn) rgn_table_enter(c, b, pc);
}

// b, published and live, found without the mutex: 'via' is patched to it
// and the table entered (as 'table' asks) if the mutex is free, else
// neither, and c passes a quiescent point. A free mutex is taken without
// waiting: those writes only save later trips through the dispatcher.
// False when b died meanwhile (c then refers to what it did before).
bool enter_found(van_cpu* c, Block* b, uint64_t pc, Link* via, Table table) {
    van_engine* e = c->e;
    if (via || table != Table::kNo) {
        EngineLock lk(e->mu, std::try_to_lock);
        if (lk.owns_lock()) {
            if (b->dead || b->verify) return false;
            if (patchable(via)) {
                link_patch(via, b);
                c->stats.links_patched++;
            }
            if (table != Table::kNo) table_enter(c, b, pc);
            quiesce(c);
            lk.unlock();
            c->freeable.free_all();
            return true;
        }
    }
    // The quiescent point without the mutex: b, still live after the
    // generation is read, was retired (if at all) after it, so it stays
    // allocated until c's next quiescent point. While c's own generation
    // stays, so does everything it refers to.
    VAN_TEST_POINT(kFoundUnlocked, c, pc);
    const uint64_t g = e->gen.load(std::memory_order_seq_cst);
    if (c->qgen.load(std::memory_order_relaxed) != g) {
        if (!self_live(b)) return false;
        ring_clear(e, &c->a);
        c->qgen.store(g, std::memory_order_seq_cst);
    }
    return true;
}

// The block to enter at pc, with the mutex taken through lk on return: a
// cached one, after verifying its page if a TLB flush asked for it, or a
// new translation (or a copy of another address space's), made with the
// mutex dropped and published in one hold of it. *transient is set when
// the translation raced with an invalidation of its page: it runs once and
// is never cached. Null with *fx filled on an instruction-fetch fault.
Block* acquire(van_cpu* c, EngineLock& lk, uint64_t pc, uint64_t mode,
               van_exit* fx, bool* transient) {
    van_engine* e = c->e;
    van_aspace* as = c->as.load(std::memory_order_relaxed);
    const uint64_t key = block_key(pc, mode);
    bool no_copy = false;
    bool no_region = false;  // a translation with a region head raced with an invalidation: none this time
    for (;;) {
        // read before the lookup: a flush after it makes a new block transient
        const uint64_t mg = as->map_gen.load(std::memory_order_acquire);
        if (as->blocks.find_unlocked(key)) {
            // in the map, but marked for verification, or dying: decide
            // under the mutex
            lk.lock();
            if (Block* b = as->blocks.find(key)) {
                if (!b->verify) return b;
                verify_page(c, lk, b);
            }
            lk.unlock();
            continue;
        }
        // Another address space's translation of the same code page at this
        // PC is copied instead of translating again (zygote's children run
        // the code it ran); not with precompiled registrations, nor for
        // profiled spaces that declare files (their counters differ).
        const bool may_copy = !no_copy && mode == 0 && e->pre_live.load(std::memory_order_acquire) == 0;
        van_page code{};
        const bool have_code = mode != kModeStep &&
                               as->ops.translate(as->ctx, pc & kPageMask, VAN_ACCESS_EXEC, &code) == 0 &&
                               code.host && (code.prot & VAN_PROT_EXEC);
        const uintptr_t host = reinterpret_cast<uintptr_t>(code.host);
        const bool copy = may_copy && have_code && e->templates.find_unlocked(template_key(key, host));
        Block* nb = nullptr;
        if (!copy) {
            // translation time only in profiling engines (two clock reads per block)
            const auto t0 = e->profile ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
            nb = translate_block(e, as, c, pc, fx, mode == kModeStep ? 1 : 0, mode == 0,
                                 have_code ? &code : nullptr, mode, !no_region);
            if (e->profile)
                c->stats.translate_ns += uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                      std::chrono::steady_clock::now() - t0)
                                                      .count());
            if (nb) VAN_TEST_POINT(kTranslated, c, pc);
        }
        lk.lock();
        if (Block* b = as->blocks.find(key)) {  // another vCPU published it meanwhile
            if (nb) free_block(nb);
            if (!b->verify) return b;
            verify_page(c, lk, b);
            lk.unlock();
            continue;
        }
        if (copy) {
            Block* src = e->templates.find(template_key(key, host));
            // a source made before the last (un)registration may have the
            // wrong region head
            if (src && src->key == key && src->host_page == host && !src->dead &&
                as->map_gen.load(std::memory_order_relaxed) == mg && (!e->profile || no_files(e, as, src->as)) &&
                src->rgn_gen == e->rgn_gen.load(std::memory_order_relaxed)) {
                Block* cb = clone_block(as, c, src, e->code_gen[code_bucket(host)].load(std::memory_order_relaxed));
                publish(c, as, cb);
                return cb;
            }
            lk.unlock();  // the source went (or the map changed): translate
            no_copy = true;
            continue;
        }
        if (!nb) return nullptr;
        nb->key = key;
        const bool raced = as->map_gen.load(std::memory_order_relaxed) != mg ||
                           e->code_gen[code_bucket(nb->host_page)].load(std::memory_order_relaxed) != nb->code_gen;
        if (nb->rgn_unit && (raced || e->rgn_gen.load(std::memory_order_relaxed) != nb->rgn_gen)) {
            // A head block runs only through a live binding: made again,
            // without a region head after a race with the page's code or
            // mapping (that one runs once, as transient blocks do, so the
            // next dispatch here makes the head again).
            free_block(nb);
            no_region = no_region || raced;
            lk.unlock();
            continue;
        }
        if (raced || no_region || (nb->pre && e->pre_gen.load(std::memory_order_acquire) != nb->pre_gen)) {
            *transient = true;
            return nb;
        }
        publish(c, as, nb);
        return nb;
    }
}

// Selects the block to enter at pc and passes a quiescent point. 'via' (the
// link that led here) is patched to it and 'table' may enter it in the
// indirect table. A published block is found without the mutex; a new one
// takes it once. Null with *fx filled on an instruction-fetch fault. The
// retired blocks it may free are freed after the mutex is dropped.
Block* select_block(van_cpu* c, uint64_t pc, uint64_t mode, van_exit* fx, Link* via, Table table) {
    van_engine* e = c->e;
    // A run's first block: c refers to nothing yet. From here on c's
    // quiescent point keeps what a lookup without the mutex finds allocated.
    if (!c->running.load(std::memory_order_relaxed)) quiesce_unlocked(c);
    {
        const auto& m = c->as.load(std::memory_order_relaxed)->blocks;
        const BlockTable* t = m.table_unlocked();
        VAN_TEST_POINT(kBlockTableRead, c, pc);
        Block* b = m.probe_unlocked(t, block_key(pc, mode));
        if (b && self_live(b) && enter_found(c, b, pc, via, table)) {
            c->stats.blocks_found_unlocked++;
            return b;
        }
    }
    EngineLock lk(e->mu, std::defer_lock);
    bool transient = false;
    const uint64_t made = c->stats.blocks_translated + c->stats.blocks_cloned;
    Block* b = acquire(c, lk, pc, mode, fx, &transient);
    if (b && !transient) {
        if (patchable(via)) {
            link_patch(via, b);
            c->stats.links_patched++;
        }
        if (table == Table::kYes ||
            (table == Table::kIfCached && c->stats.blocks_translated + c->stats.blocks_cloned == made))
            table_enter(c, b, pc);
    }
    quiesce(c);
    if (b && transient) retire(e, b);  // after quiesce: freed only after the next one
    lk.unlock();
    c->freeable.free_all();
    return b;
}

uint32_t make_exit(van_exit* out, const van_exit& ex) {
    if (out) *out = ex;
    return ex.kind;
}

}  // namespace

// ---- slow paths called from gadgets ------------------------------------------------------

namespace {

inline uint64_t& slot(van_cpu_state* st, uint32_t s) {
    return reinterpret_cast<uint64_t*>(st)[s];
}

// The slow paths' plain (non-atomic) copies to and from guest memory, and
// nothing else. Under ThreadSanitizer they are out-of-line leaves, so that
// the tests' suppressions (tests/tsan_suppressions.cc) can name exactly
// them: a guest program whose threads race races on the host too.
#if defined(__SANITIZE_THREAD__)
#define VAN_GUEST_ACCESS [[gnu::noinline]]
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define VAN_GUEST_ACCESS [[gnu::noinline]]
#endif
#endif
#if !defined(VAN_GUEST_ACCESS)
#define VAN_GUEST_ACCESS inline
#endif
// n bytes, with the sizes of single accesses as fixed-size copies (one
// load and one store, no call)
inline void copy_n(void* dst, const void* src, size_t n) {
    switch (n) {
    case 1: std::memcpy(dst, src, 1); return;
    case 2: std::memcpy(dst, src, 2); return;
    case 4: std::memcpy(dst, src, 4); return;
    case 8: std::memcpy(dst, src, 8); return;
    case 16: std::memcpy(dst, src, 16); return;
    default: std::memcpy(dst, src, n); return;
    }
}

// A general register's bytes (esize 1, 2, 4 or 8)
inline void copy_gpr(void* dst, const void* src, size_t esize) {
    switch (esize) {
    case 1: std::memcpy(dst, src, 1); return;
    case 2: std::memcpy(dst, src, 2); return;
    case 4: std::memcpy(dst, src, 4); return;
    default: std::memcpy(dst, src, 8); return;
    }
}

VAN_GUEST_ACCESS void van_guest_copy(void* dst, const void* src, size_t n) {
    copy_n(dst, src, n);
}
VAN_GUEST_ACCESS void van_guest_zero(void* dst, size_t n) { std::memset(dst, 0, n); }

// cm: a cache maintenance instruction (ESR CM and WnR set; checked as a read).
uint32_t fault_exit(van_cpu* c, const uint64_t* cursor, const uint64_t* block, uint64_t addr,
                    uint32_t access, uint32_t fault, bool alignment, bool cm = false) {
    van_cpu_state* st = c->a.state;
    st->pc = pc_of(block, cursor);
    van_exit& ex = c->hexit;
    ex = {};
    ex.kind = alignment ? VAN_EXIT_ALIGNMENT : VAN_EXIT_PAGE_FAULT;
    ex.pc = st->pc;
    ex.fault_addr = addr;
    ex.access = access;
    ex.fault = alignment ? 0 : fault;
    const uint32_t fsc = alignment ? kFscAlignment
                         : fault == VAN_FAULT_TRANSLATION ? kFscTranslationL3 : kFscPermissionL3;
    ex.esr = esr_ec(kEcDabt) | fsc | ((access & VAN_ACCESS_WRITE) || cm ? (1u << 6) : 0) |
             (cm ? (1u << 8) : 0);
    return VAN_VC_EXIT_HELPER;
}

}  // namespace

extern "C" uint32_t van::van_h_mem(VcpuAsm* a, uint64_t va, uint64_t op, uint32_t desc,
                                   const uint64_t* cursor, const uint64_t* block) {
    van_cpu* c = cpu_of(a);
    van_cpu_state* st = a->state;
    c->stats.slow_accesses++;
    const uint32_t size_log2 = desc & VAN_D_SIZE_MASK;
    const uint32_t esize = 1u << size_log2;
    const bool pair = desc & VAN_D_PAIR, store = desc & VAN_D_STORE;
    const bool vreg = desc & VAN_D_VREG;  // FP/SIMD register (up to 16 bytes, zero-extended)
    const uint32_t bytes = esize * (pair ? 2 : 1);
    const uint32_t access = store ? VAN_ACCESS_WRITE : VAN_ACCESS_READ;
    const uint32_t rt = op & 0xff;
    const uint32_t rn = (op >> 8) & 0xff;
    const uint32_t rt2 = (op >> 16) & 0xff;
    const int64_t off = int64_t(op) >> 24;
    const uint64_t ua = (desc & VAN_D_LITERAL) ? va : (va & kTagMask);

    if ((desc & VAN_D_ORDERED) && (ua & (esize - 1)))
        return fault_exit(c, cursor, block, va, access, 0, true);

    // Translate every page of the access before moving any byte.
    const uint64_t p0 = ua & kPageMask;
    const uint64_t p1 = (ua + bytes - 1) & kPageMask;
    uint32_t fault = 0;
    uint8_t* h0 = tlb_page(c, p0, access, &fault);
    if (!h0) return fault_exit(c, cursor, block, va, access, fault, false);
    uint8_t* h1 = nullptr;
    if (p1 != p0) {
        h1 = tlb_page(c, p1, access, &fault);
        if (!h1) return fault_exit(c, cursor, block, (va & ~kTagMask) | p1, access, fault, false);
    }
    const uint32_t in0 = p1 != p0 ? uint32_t(p1 - ua) : bytes;
    uint8_t* host = h0 + (ua - p0);

    if (vreg) {
        uint8_t buf[64] = {};  // room for a fixed-size second copy (page crossing)
        if (store) {
            std::memcpy(buf, st->v[rt], esize);
            if (pair) std::memcpy(buf + esize, st->v[rt2], esize);
            van_guest_copy(host, buf, in0);
            if (in0 < bytes) van_guest_copy(h1, buf + in0, bytes - in0);
        } else {
            van_guest_copy(buf, host, in0);
            if (in0 < bytes) van_guest_copy(buf + in0, h1, bytes - in0);
            uint64_t r1[2] = {0, 0}, r2[2] = {0, 0};
            std::memcpy(r1, buf, esize);
            if (pair) std::memcpy(r2, buf + esize, esize);
            if (desc & VAN_D_WB_PRE) slot(st, rn) = va;
            if (desc & VAN_D_WB_POST) slot(st, rn) = va + uint64_t(off);
            std::memcpy(st->v[rt], r1, 16);
            if (pair) std::memcpy(st->v[rt2], r2, 16);
            return 0;
        }
    } else if (store) {
        uint8_t buf[32];  // room for a fixed-size second copy (page crossing)
        const uint64_t v1 = slot(st, rt);
        copy_gpr(buf, &v1, esize);
        if (pair) {
            const uint64_t v2 = slot(st, rt2);
            copy_gpr(buf + esize, &v2, esize);
        }
        if (desc & VAN_D_ORDERED) {
            switch (size_log2) {
            case 0: __atomic_store_n(host, uint8_t(v1), __ATOMIC_RELEASE); break;
            case 1: __atomic_store_n(reinterpret_cast<uint16_t*>(host), uint16_t(v1), __ATOMIC_RELEASE); break;
            case 2: __atomic_store_n(reinterpret_cast<uint32_t*>(host), uint32_t(v1), __ATOMIC_RELEASE); break;
            default: __atomic_store_n(reinterpret_cast<uint64_t*>(host), v1, __ATOMIC_RELEASE); break;
            }
        } else {
            van_guest_copy(host, buf, in0);
            if (in0 < bytes) van_guest_copy(h1, buf + in0, bytes - in0);
        }
    } else {
        uint8_t buf[32] = {};  // room for a fixed-size second copy (page crossing)
        if (desc & VAN_D_ORDERED) {
            uint64_t v = 0;
            switch (size_log2) {
            case 0: v = __atomic_load_n(host, __ATOMIC_ACQUIRE); break;
            case 1: v = __atomic_load_n(reinterpret_cast<uint16_t*>(host), __ATOMIC_ACQUIRE); break;
            case 2: v = __atomic_load_n(reinterpret_cast<uint32_t*>(host), __ATOMIC_ACQUIRE); break;
            default: v = __atomic_load_n(reinterpret_cast<uint64_t*>(host), __ATOMIC_ACQUIRE); break;
            }
            std::memcpy(buf, &v, 8);
        } else {
            van_guest_copy(buf, host, in0);
            if (in0 < bytes) van_guest_copy(buf + in0, h1, bytes - in0);
        }
        auto value = [&](uint32_t k) {
            uint64_t v = 0;
            copy_gpr(&v, buf + k * esize, esize);
            if (desc & VAN_D_SIGNED) {
                const unsigned sh = 64 - 8 * esize;
                v = uint64_t(int64_t(v << sh) >> sh);
                if (!(desc & VAN_D_DEST64)) v &= 0xffffffffull;
            }
            return v;
        };
        const uint64_t v1 = value(0);
        const uint64_t v2 = pair ? value(1) : 0;
        if (desc & VAN_D_WB_PRE) slot(st, rn) = va;
        if (desc & VAN_D_WB_POST) slot(st, rn) = va + uint64_t(off);
        slot(st, rt) = v1;
        if (pair) slot(st, rt2) = v2;
        st->sink_slot = 0;
        return 0;
    }
    if (desc & VAN_D_WB_PRE) slot(st, rn) = va;
    if (desc & VAN_D_WB_POST) slot(st, rn) = va + uint64_t(off);
    return 0;
}

extern "C" uint64_t van::van_h_addr(VcpuAsm* a, uint64_t va, uint64_t, uint32_t desc,
                                    const uint64_t* cursor, const uint64_t* block) {
    van_cpu* c = cpu_of(a);
    c->stats.slow_accesses++;
    const uint32_t bytes = (desc & 0xff) + 1;
    const uint32_t access = (desc & VAN_A_WRITE) ? VAN_ACCESS_WRITE : VAN_ACCESS_READ;
    const uint32_t align = (desc >> VAN_A_ALIGN_SHIFT) & 0xf;
    const uint64_t ua = va & kTagMask;
    if (align && (ua & ((1ull << align) - 1)))
        return fault_exit(c, cursor, block, va, access, 0, true);
    const uint64_t p0 = ua & kPageMask;
    const uint64_t p1 = (ua + bytes - 1) & kPageMask;
    uint32_t fault = 0;
    uint8_t* h0 = tlb_page(c, p0, access, &fault);
    if (!h0) return fault_exit(c, cursor, block, va, access, fault, false);
    if (p1 == p0) return reinterpret_cast<uint64_t>(h0 + (ua - p0));
    uint8_t* h1 = tlb_page(c, p1, access, &fault);
    if (!h1) return fault_exit(c, cursor, block, (va & ~kTagMask) | p1, access, fault, false);
    // Both pages are translated: the access goes through the bounce buffer.
    const uint32_t n0 = uint32_t(p1 - ua);
    if (bytes > sizeof(c->bounce)) std::abort();
    if (access == VAN_ACCESS_WRITE) {
        c->bounce_dst[0] = h0 + (ua - p0);
        c->bounce_len[0] = n0;
        c->bounce_dst[1] = h1;
        c->bounce_len[1] = bytes - n0;
        c->bounce_pending = true;
    } else {
        van_guest_copy(c->bounce, h0 + (ua - p0), n0);
        van_guest_copy(c->bounce + n0, h1, bytes - n0);
    }
    return reinterpret_cast<uint64_t>(c->bounce);
}

extern "C" void van::van_h_commit(VcpuAsm* a) {
    van_cpu* c = cpu_of(a);
    if (!c->bounce_pending) return;
    van_guest_copy(c->bounce_dst[0], c->bounce, c->bounce_len[0]);
    van_guest_copy(c->bounce_dst[1], c->bounce + c->bounce_len[0], c->bounce_len[1]);
    c->bounce_pending = false;
}

extern "C" uint32_t van::van_h_dc_zva(VcpuAsm* a, uint64_t va, uint64_t, uint32_t,
                                      const uint64_t* cursor, const uint64_t* block) {
    van_cpu* c = cpu_of(a);
    const uint64_t ua = va & kTagMask & ~uint64_t(VAN_PROFILE_DCZVA_BYTES - 1);
    uint32_t fault = 0;
    uint8_t* h = tlb_page(c, ua & kPageMask, VAN_ACCESS_WRITE, &fault);
    if (!h) return fault_exit(c, cursor, block, va, VAN_ACCESS_WRITE, fault, false);
    van_guest_zero(h + (ua & ~kPageMask), VAN_PROFILE_DCZVA_BYTES);
    return 0;
}

extern "C" uint32_t van::van_h_dc_va(VcpuAsm* a, uint64_t va, uint64_t, uint32_t,
                                     const uint64_t* cursor, const uint64_t* block) {
    van_cpu* c = cpu_of(a);
    uint32_t fault = 0;
    if (!tlb_page(c, va & kTagMask & kPageMask, VAN_ACCESS_READ, &fault))
        return fault_exit(c, cursor, block, va, VAN_ACCESS_READ, fault, false, true);
    return 0;
}

extern "C" uint32_t van::van_h_ic_ivau(VcpuAsm* a, uint64_t va, uint64_t, uint32_t,
                                       const uint64_t* cursor, const uint64_t* block) {
    van_cpu* c = cpu_of(a);
    van_engine* e = c->e;
    const uint64_t ua = va & kTagMask;
    uint32_t fault = 0;
    uint8_t* h = tlb_page(c, ua & kPageMask, VAN_ACCESS_READ, &fault);
    if (!h) return fault_exit(c, cursor, block, va, VAN_ACCESS_READ, fault, false, true);
    VAN_TEST_POINT(kIcIvau, c, va);
    {
        std::lock_guard<EngineMutex> lock(e->mu);
        kill_code_host(e, reinterpret_cast<uintptr_t>(h), VAN_GUEST_PAGE_SIZE);
    }
    VAN_TEST_POINT(kIcIvauDone, c, va);
    if (e->cfg.code_invalidated) e->cfg.code_invalidated(e->cfg.hook_ctx, ua & kPageMask, h);
    a->state->pc = pc_of(block, cursor) + 4;
    return VAN_VC_EXIT_DISPATCH;
}

// ---- C API ---------------------------------------------------------------------------------

extern "C" {

van_engine* van_engine_create(const van_engine_config* cfg) {
    auto* e = new (std::nothrow) van_engine;
    if (!e) return nullptr;
    if (cfg) e->cfg = *cfg;
    if (e->cfg.max_block_insns == 0) e->cfg.max_block_insns = 256;
    if (e->cfg.max_block_insns > 1024) e->cfg.max_block_insns = 1024;
    if (e->cfg.cache_bytes == 0) e->cfg.cache_bytes = kDefaultCacheBytes;
    e->profile = (e->cfg.flags & VAN_ENGINE_F_PROFILE) != 0;
    Link& s = e->sentinel;
    s.gadget = kGadgetAddr[G_unresolved];
    s.op = reinterpret_cast<const uint64_t*>(&s.self);
    s.target_pc = ~0ull;
    s.self = &s;
    rgn_init(e);
    return e;
}

void van_engine_destroy(van_engine* e) {
    if (!e) return;
    while (!e->spaces.empty()) van_aspace_destroy(e->spaces.back());
    while (!e->cpus.empty()) van_cpu_destroy(e->cpus.back());
    free_dead(e);  // no vCPU left: everything retired
    rgn_destroy(e);
    delete e;
}

van_aspace* van_aspace_create(van_engine* e, const van_mmu_ops* ops, void* ctx) {
    if (!e || !ops || !ops->translate) return nullptr;
    auto* as = new (std::nothrow) van_aspace;
    if (!as) return nullptr;
    as->itab = static_cast<PcLink*>(std::aligned_alloc(64, sizeof(PcLink) * VAN_ITAB_ENTRIES));
    if (!as->itab) {
        delete as;
        return nullptr;
    }
    as->e = e;
    as->ops = *ops;
    as->ctx = ctx;
    itab_clear(e, as->itab);
    std::lock_guard<EngineMutex> lock(e->mu);
    as->asid = e->next_asid++;
    e->spaces.push_back(as);
    return as;
}

void van_aspace_destroy(van_aspace* as) {
    if (!as) return;
    van_engine* e = as->e;
    {
        std::lock_guard<EngineMutex> lock(e->mu);
        for (van_cpu* c : e->cpus)
            if (c->as.load(std::memory_order_relaxed) == as) {
                c->as.store(nullptr, std::memory_order_relaxed);
                c->a.itab = nullptr;
                c->a.ntab = e->rgn_empty_ntab;
                ring_clear(e, &c->a);
            }
        for_banks_of(e, as, [](van_cpu* c, van_cpu::TlbBank& b) {
            bank_flush(c, b);
            b.as = nullptr;
        });
        as->destroying = true;
        kill_all(e, as);
        // no vCPU has the space selected: its native table goes with it
        std::free(as->ntab);
        as->ntab = nullptr;
        for (auto& [pc, r] : as->rgn_gadget_recs) delete r;
        as->rgn_gadget_recs.clear();
        // Its retired blocks go like any others: a vCPU of another space may
        // have found one as a copy source without the mutex (they never
        // refer to the space).
        free_dead(e);
        for (size_t i = 0; i < e->spaces.size(); ++i)
            if (e->spaces[i] == as) {
                e->spaces.erase(e->spaces.begin() + long(i));
                break;
            }
    }
    std::free(as->itab);
    delete as;
}

void van_aspace_invalidate(van_aspace* as, uint64_t va, uint64_t len) {
    if (!as || len == 0) return;
    const PageRange r = page_range(va, len);
    if (r.all) {
        van_aspace_invalidate_all(as);
        return;
    }
    van_engine* e = as->e;
    std::lock_guard<EngineMutex> lock(e->mu);
    as->map_gen.fetch_add(1, std::memory_order_release);
    rgn_kill_range(e, as, r.lo, r.hi);
    for (Block* b : blocks_in(as, r)) kill_block(e, b);
    for_banks_of(e, as, [&](van_cpu* c, van_cpu::TlbBank& b) { bank_flush_range(c, b, r.lo, r.hi - r.lo); });
    free_dead(e);
}

void van_aspace_invalidate_all(van_aspace* as) {
    if (!as) return;
    van_engine* e = as->e;
    std::lock_guard<EngineMutex> lock(e->mu);
    as->map_gen.fetch_add(1, std::memory_order_release);
    kill_all(e, as);
    flush_banks_for_all_of(e, as);
    free_dead(e);
}

void van_aspace_flush_tlb(van_aspace* as, uint64_t va, uint64_t len) {
    if (!as || len == 0) return;
    van_engine* e = as->e;
    const PageRange r = page_range(va, len);
    std::lock_guard<EngineMutex> lock(e->mu);
    as->map_gen.fetch_add(1, std::memory_order_release);
    rgn_kill_range(e, as, r.lo, r.hi);  // bindings are killed, not verified
    for (Block* b : blocks_in(as, r)) mark_verify(b);
    if (r.all)
        flush_banks_for_all_of(e, as);
    else
        for_banks_of(e, as, [&](van_cpu* c, van_cpu::TlbBank& b) { bank_flush_range(c, b, r.lo, r.hi - r.lo); });
    free_dead(e);
}

void van_aspace_flush_tlb_deferred(van_aspace* as, uint64_t va, uint64_t len) {
    if (!as || len == 0) return;
    van_engine* e = as->e;
    const PageRange r = page_range(va, len);
    std::lock_guard<EngineMutex> lock(e->mu);
    as->map_gen.fetch_add(1, std::memory_order_release);
    rgn_kill_range(e, as, r.lo, r.hi);
    for (Block* b : blocks_in(as, r)) mark_verify(b);
    free_dead(e);
}

void van_engine_invalidate_code(van_engine* e, const void* host, size_t len) {
    if (!e) return;
    std::lock_guard<EngineMutex> lock(e->mu);
    kill_code_host(e, reinterpret_cast<uintptr_t>(host), len);
    free_dead(e);
}

van_cpu* van_cpu_create(van_engine* e) {
    if (!e) return nullptr;
    auto* c = new (std::nothrow) van_cpu;
    if (!c) return nullptr;
    c->e = e;
    bool ok = true;
    for (van_cpu::TlbBank& b : c->banks) {
        b.r = tlb_alloc();
        b.w = tlb_alloc();
        ok = ok && b.r && b.w;
    }
    c->bank = &c->banks[0];
    c->a.rtlb = c->bank->r;
    c->a.wtlb = c->bank->w;
    if (!ok) {
        for (van_cpu::TlbBank& b : c->banks) {
            tlb_free(b.r);
            tlb_free(b.w);
        }
        delete c;
        return nullptr;
    }
    for (van_cpu::TlbBank& b : c->banks) {
        tlb_init(b.r);
        tlb_init(b.w);
        b.log.reserve(kTlbLogMax);
    }
    static_assert(sizeof(van_tlb_entry) == sizeof(TlbEntry) && offsetof(van_tlb_entry, tag) == 0 &&
                  offsetof(van_tlb_entry, addend) == 8);
    c->pre_env.rtlb = reinterpret_cast<const van_tlb_entry*>(c->a.rtlb);
    c->pre_env.wtlb = reinterpret_cast<const van_tlb_entry*>(c->a.wtlb);
    c->pre_env.pending = &c->a.pending;
    c->pre_env.tlb_mask = VAN_TLB_ENTRIES - 1;
    c->a.pre_env = &c->pre_env;
    ring_clear(e, &c->a);
    rgn_spw_drop(&c->a);
    c->a.ntab = e->rgn_empty_ntab;
    std::lock_guard<EngineMutex> lock(e->mu);
    rgn_fill_tails(e, &c->a);
    e->cpus.push_back(c);
    return c;
}

void van_cpu_destroy(van_cpu* c) {
    if (!c) return;
    van_engine* e = c->e;
    {
        std::lock_guard<EngineMutex> lock(e->mu);
        for (size_t i = 0; i < e->cpus.size(); ++i)
            if (e->cpus[i] == c) {
                e->cpus.erase(e->cpus.begin() + long(i));
                break;
            }
        free_dead(e);
    }
    for (van_cpu::TlbBank& b : c->banks) {
        tlb_free(b.r);
        tlb_free(b.w);
    }
    delete c;
}

void van_cpu_set_aspace(van_cpu* c, van_aspace* as) {
    // the early check without the mutex: a destroy on another thread may
    // deselect the space meanwhile (it then holds neither value)
    if (!c || c->as.load(std::memory_order_relaxed) == as) return;
    std::lock_guard<EngineMutex> lock(c->e->mu);
    if (van_aspace* old = c->as.load(std::memory_order_relaxed)) old->last_used = ++c->e->use_clock;
    if (as) as->last_used = ++c->e->use_clock;
    c->stats.aspace_switches++;
    c->as.store(as, std::memory_order_relaxed);
    c->a.itab = as ? as->itab : nullptr;
    c->a.ntab = as && as->ntab ? as->ntab : c->e->rgn_empty_ntab;
    rgn_spw_drop(&c->a);
    if (!as) {  // the banks stay
        ring_clear(c->e, &c->a);
        return;
    }
    // The space's bank if this vCPU kept one, else the least recently used
    // bank, emptied
    van_cpu::TlbBank* nb = nullptr;
    for (van_cpu::TlbBank& b : c->banks)
        if (b.as == as) nb = &b;
    if (nb && nb->stale.load(std::memory_order_relaxed)) bank_flush(c, *nb);
    if (!nb) {
        nb = &c->banks[0];
        for (van_cpu::TlbBank& b : c->banks)
            if (!b.as || (nb->as && b.used < nb->used)) nb = &b;
        bank_flush(c, *nb);
        nb->as = as;
        c->stats.tlb_bank_misses++;
    }
    nb->used = c->e->use_clock;
    c->bank = nb;
    c->a.rtlb = nb->r;
    c->a.wtlb = nb->w;
    c->pre_env.rtlb = reinterpret_cast<const van_tlb_entry*>(nb->r);
    c->pre_env.wtlb = reinterpret_cast<const van_tlb_entry*>(nb->w);
    ring_clear(c->e, &c->a);
}

void van_cpu_flush_tlb(van_cpu* c) {
    if (!c) return;
    std::lock_guard<EngineMutex> lock(c->e->mu);
    // every bank: the entries of the address spaces kept are as stale as
    // the selected one's (device memory unmapped without a page table
    // change)
    for (van_cpu::TlbBank& b : c->banks)
        if (b.as) bank_flush(c, b);
}

void van_cpu_flush_tlb_range(van_cpu* c, van_aspace* as, uint64_t va, uint64_t len) {
    if (!c || !as || len == 0) return;
    const PageRange r = page_range(va, len);
    std::lock_guard<EngineMutex> lock(c->e->mu);
    for (van_cpu::TlbBank& b : c->banks) {
        if (b.as != as) continue;
        if (r.all) bank_flush(c, b);
        else bank_flush_range(c, b, r.lo, r.hi - r.lo);
    }
}

// The engine's own pending bit (VAN_RGN_PENDING_KILL) is never set, cleared
// or reported through these.
void van_cpu_post(van_cpu* c, uint32_t bits) {
    __atomic_fetch_or(&c->a.pending, bits & kKnownPending, __ATOMIC_SEQ_CST);
}
void van_cpu_clear(van_cpu* c, uint32_t bits) {
    __atomic_fetch_and(&c->a.pending, ~(bits & ~uint32_t(VAN_RGN_PENDING_KILL)), __ATOMIC_SEQ_CST);
}
uint32_t van_cpu_pending(const van_cpu* c) {
    return __atomic_load_n(&c->a.pending, __ATOMIC_SEQ_CST) & ~uint32_t(VAN_RGN_PENDING_KILL);
}
void van_cpu_get_stats(const van_cpu* c, van_stats* out) {
    *out = c->stats;
    out->blocks_invalidated = c->blocks_invalidated.load(std::memory_order_relaxed);
    out->tlb_flushes = c->tlb_flushes.load(std::memory_order_relaxed);
    out->rgn_enters = c->a.rgn_stat[VAN_RGN_STAT_ENTERS];
    out->rgn_exits = c->a.rgn_stat[VAN_RGN_STAT_EXITS];
    out->rgn_steps = c->a.rgn_stat[VAN_RGN_STAT_STEPS];
    out->rgn_polls = c->a.rgn_stat[VAN_RGN_STAT_POLLS];
    out->rgn_indirect = c->a.rgn_stat[VAN_RGN_STAT_INDIRECT];
    out->rgn_syscalls = c->a.rgn_stat[VAN_RGN_STAT_INSN];
}

uint64_t van_engine_blocks_invalidated(const van_engine* e) {
    return e ? e->blocks_invalidated.load(std::memory_order_relaxed) : 0;
}

void van_cpu_state_init(van_cpu_state* st) { std::memset(st, 0, sizeof(*st)); }

}  // extern "C"

namespace {

uint32_t run(van_cpu* c, van_cpu_state* st, uint64_t budget, van_exit* out, bool step) {
    van_exit ex{};
    van_aspace* as = c->as.load(std::memory_order_relaxed);
    van_engine* e = c->e;
    c->stats.runs++;
    if (!as) {
        ex.kind = VAN_EXIT_PAGE_FAULT;
        ex.pc = ex.fault_addr = st->pc;
        ex.access = VAN_ACCESS_EXEC;
        ex.fault = VAN_FAULT_TRANSLATION;
        ex.esr = esr_ec(kEcIabt) | kFscTranslationL3;
        return make_exit(out, ex);
    }
    if (c->bank->stale.load(std::memory_order_acquire)) {
        std::lock_guard<EngineMutex> lock(e->mu);
        if (c->bank->stale.load(std::memory_order_relaxed)) bank_flush(c, *c->bank);
    }
    VcpuAsm& a = c->a;
    a.state = st;
    a.itab = as->itab;
    const int64_t kUnlimited = INT64_MAX;
    a.budget = budget == 0 || budget > uint64_t(kUnlimited) ? kUnlimited : int64_t(budget);

    // Guest FP control and status in the host registers while the stream runs.
    const uint64_t host_fpcr = read_fpcr(), host_fpsr = read_fpsr();
    const uint64_t guest_fpcr = st->fpcr & VAN_PROFILE_FPCR_WRITABLE;
    if (host_fpcr != guest_fpcr) write_fpcr(guest_fpcr);
    write_fpsr(st->fpsr & VAN_PROFILE_FPSR_WRITABLE);
    st->zero_slot = 0;
    monitor_clear(st);  // exception return clears the local monitor
    c->bounce_pending = false;

    const uint64_t mode = step ? kModeStep : 0;
    bool first = true;
    Block* next = nullptr;  // block to enter without a lookup (selected by an exit below)
    // the first block through the indirect table, without the mutex
    FastEntry fe{};
    bool fast = !step && !van_cpu_pending(c) && enter_cached(c, as, st->pc, &fe);
    for (;;) {
        if (step && !first) {  // the one instruction has run
            ex = {};
            ex.kind = VAN_EXIT_BUDGET;
            ex.pc = st->pc;
            break;
        }
        uint32_t p = __atomic_load_n(&a.pending, __ATOMIC_SEQ_CST);
        if (p & VAN_RGN_PENDING_KILL) {
            // a binding of this space was killed: leave nothing in the rings
            // that may lead into it (engine-internal, never reported)
            __atomic_fetch_and(&a.pending, ~uint32_t(VAN_RGN_PENDING_KILL), __ATOMIC_SEQ_CST);
            ring_clear(e, &a);
            p &= ~uint32_t(VAN_RGN_PENDING_KILL);
        }
        if (p) {
            ex.kind = (p & VAN_PENDING_STOP) ? VAN_EXIT_STOP : VAN_EXIT_IRQ;
            ex.pc = st->pc;
            ex.pending = p;
            break;
        }
        // b was live at this vCPU's last quiescent point (or is a transient
        // retired after it): it stays allocated until the next one.
        Block* b = next;
        next = nullptr;
        const void* gadget = nullptr;
        const uint64_t* op = nullptr;
        uint64_t ninsn = 0;
        if (fast) {  // through its self link, as a table hit in a gadget enters it
            gadget = reinterpret_cast<const void*>(fe.gadget);
            op = reinterpret_cast<const uint64_t*>(fe.op);
            ninsn = fe.ninsn;
            fast = false;
        } else {
            if (!b) {
                van_exit fx{};
                b = select_block(c, st->pc, mode, &fx, nullptr, first && !step ? Table::kIfCached : Table::kNo);
                if (!b) {
                    ex = fx;
                    break;
                }
            }
            gadget = reinterpret_cast<const void*>(b->stream[0]);
            op = &b->stream[1];
            ninsn = b->ninsn;
        }
        if (!first && a.budget < int64_t(ninsn)) {
            ex.kind = VAN_EXIT_BUDGET;
            ex.pc = st->pc;
            break;
        }
        a.budget -= int64_t(ninsn);
        if (a.budget < 0) a.budget = 0;
        first = false;
        c->stats.dispatches++;

        // Enter the stream itself: b->self is reset once b is killed.
        const int64_t budget_in = a.budget;
        const uint32_t code = van_enter(&a, st, gadget, op);
        st->zero_slot = 0;
        c->stats.insns_entered += ninsn + uint64_t(budget_in - a.budget);

        bool done = false;
        switch (code) {
        case VAN_VC_EXIT_INSN: {
            const uint64_t raw = a.exit_raw;
            const uint32_t insn = uint32_t(raw);
            ex = {};
            ex.kind = uint32_t(raw >> 40);
            ex.flags = uint32_t(raw >> 32) & 0xff;
            ex.insn = insn;
            ex.pc = st->pc;
            if (ex.kind == VAN_EXIT_SYSCALL) {
                ex.imm = (insn >> 5) & 0xffff;
                ex.esr = esr_ec(kEcSvc) | ex.imm;
                st->pc += 4;
                ex.pc = st->pc;
            } else if (ex.kind == VAN_EXIT_BREAKPOINT) {
                ex.imm = (insn >> 5) & 0xffff;
                ex.esr = esr_ec(kEcBrk) | ex.imm;
            } else {
                if ((insn & 0xffe0001fu) == 0xd4400000u) ex.imm = (insn >> 5) & 0xffff;  // HLT
                else if ((insn >> 16) == 0) ex.imm = insn & 0xffff;                       // UDF
                ex.esr = esr_ec(kEcUnknown);
            }
            done = true;
            break;
        }
        case VAN_VC_EXIT_RESOLVE: {
            c->stats.resolve_exits++;
            // The gadget set st->pc to the link's target. The link may
            // belong to a block killed meanwhile; it is not freed before
            // this vCPU's next quiescent point, and select_block reads it
            // only under the mutex (its block was published under it).
            Link* l = a.exit_link;
            if (step) break;
            van_exit fx{};
            Block* t = select_block(c, st->pc, mode, &fx, l, Table::kNo);
            if (!t) {
                ex = fx;
                done = true;
                break;
            }
            next = t;
            break;
        }
        case VAN_VC_EXIT_INDIRECT: {
            c->stats.indirect_misses++;
            if (step) break;
            van_exit fx{};
            const uint64_t made = c->stats.blocks_translated + c->stats.blocks_cloned;
            Block* t = select_block(c, st->pc, mode, &fx, nullptr, Table::kYes);
            if (t && c->stats.blocks_translated + c->stats.blocks_cloned == made) c->stats.indirect_cached++;
            if (!t) {
                ex = fx;
                done = true;
                break;
            }
            next = t;
            break;
        }
        case VAN_VC_EXIT_DISPATCH:
            break;
        case VAN_VC_EXIT_PENDING:
            break;  // the poll at the top reports it with st->pc = target
        case VAN_VC_EXIT_RGN_POLL:
            break;  // like PENDING; the budget check below reports an exhausted budget
        case VAN_VC_EXIT_RGN_RESOLVE: {
            // an unresolved exit link of a binding to an exit block (the
            // link may belong to a binding killed meanwhile; select_block
            // reads it only under the mutex)
            c->stats.resolve_exits++;
            van_exit fx{};
            Block* t = select_block(c, st->pc, kModeExit, &fx, a.exit_link, Table::kNo);
            if (!t) {
                ex = fx;
                done = true;
                break;
            }
            next = t;
            break;
        }
        case VAN_VC_EXIT_RGN_STEP: {
            // region code left the instruction at st->pc to gadget code: its
            // exit block, which ends before the next word the unit covers
            van_exit fx{};
            Block* t = select_block(c, st->pc, kModeExit, &fx, nullptr, Table::kNo);
            if (!t) {
                ex = fx;
                done = true;
                break;
            }
            next = t;
            break;
        }
        case VAN_VC_EXIT_BUDGET:
            ex = {};
            ex.kind = VAN_EXIT_BUDGET;
            ex.pc = st->pc;
            done = true;
            break;
        case VAN_VC_EXIT_PCALIGN:
            ex = {};
            ex.kind = VAN_EXIT_PC_ALIGNMENT;
            ex.pc = ex.fault_addr = st->pc;
            ex.access = VAN_ACCESS_EXEC;
            ex.esr = esr_ec(kEcPcAlign);
            done = true;
            break;
        case VAN_VC_EXIT_HELPER:
            ex = c->hexit;
            done = true;
            break;
        case VAN_VC_EXIT_SPALIGN_AT:
            st->pc = pc_of(a.exit_block, a.exit_cursor);
            [[fallthrough]];
        case VAN_VC_EXIT_SPALIGN:
            ex = {};
            ex.kind = VAN_EXIT_SP_ALIGNMENT;
            ex.pc = st->pc;
            ex.fault_addr = st->sp;
            ex.esr = esr_ec(kEcSpAlign);
            done = true;
            break;
        default:
            std::abort();
        }
        if (done) break;
    }

    // No block reference survives this point; the ring is cleared before the
    // next entry if anything was retired meanwhile. The retired blocks this
    // vCPU held back are freed here unless another thread holds the mutex
    // (then by the next quiescent point of any vCPU, or the next run here).
    c->running.store(false, std::memory_order_seq_cst);
    if (e->ndead.load(std::memory_order_seq_cst) != 0) {
        std::unique_lock<EngineMutex> lock(e->mu, std::try_to_lock);
        if (lock.owns_lock()) {
            free_dead(e, &c->freeable);
            lock.unlock();
            c->freeable.free_all();
        }
    }

    st->fpsr = uint32_t(read_fpsr()) & VAN_PROFILE_FPSR_WRITABLE;
    write_fpsr(host_fpsr);
    monitor_clear(st);  // every exit to the kernel clears the local monitor
    if (read_fpcr() != host_fpcr) write_fpcr(host_fpcr);
    st->pc = ex.pc;
    return make_exit(out, ex);
}

}  // namespace

extern "C" {

uint32_t van_run(van_cpu* c, van_cpu_state* st, uint64_t budget, van_exit* out) {
    return run(c, st, budget, out, false);
}

uint32_t van_run_step(van_cpu* c, van_cpu_state* st, van_exit* out) {
    return run(c, st, 1, out, true);
}

}  // extern "C"
