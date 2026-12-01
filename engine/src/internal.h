// SPDX-License-Identifier: GPL-2.0-or-later
//
// Engine internals shared by the engine's sources and its tests. Layouts of
// the structures the gadgets read are pinned against van_offsets.h, which the
// gadget generator writes.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "van/cpu_profile.h"
#include "van/engine.h"
#include "van_offsets.h"
#include "van_unit_abi.h"

struct van_aspace;
struct van_engine;
struct van_cpu;

namespace van {

struct VcpuAsm;
struct Block;

extern "C" {
#define VAN_G(n) void van_g_##n(void);
#include "gadget_list.inc"
#undef VAN_G
// Enters the stream at (gadget, *op); returns a VAN_VC_EXIT_* or VAN_EXIT_* code.
uint32_t van_enter(VcpuAsm* vcpu, van_cpu_state* st, const void* gadget, const uint64_t* op);
// Region tails and trampolines unit code reaches through VcpuAsm::rh
// (gen_gadgets.py rgn_tails; _p pinned map, _s state map).
void van_rgn_exit_p(void);
void van_rgn_step_p(void);
void van_rgn_poll_p(void);
void van_rgn_insn_p(void);
void van_rgn_indirect_p(void);
void van_rgn_link_gadgets_p(void);
void van_rgn_exit_s(void);
void van_rgn_step_s(void);
void van_rgn_poll_s(void);
void van_rgn_insn_s(void);
void van_rgn_indirect_s(void);
void van_rgn_link_gadgets_s(void);
// Entry of the record of an uncovered indirect target (x27 = the target).
void van_rgn_gadget_target_p(void);
void van_rgn_gadget_target_s(void);
void van_rgn_fill(void);
void van_rgn_spw(void);
void van_rgn_resolve(void);
void van_rgn_link_resolve(void);
void van_rgn_ring_empty(void);
// Slow paths called from gadgets (cursor = x21, block = x27).
uint32_t van_h_mem(VcpuAsm* vcpu, uint64_t va, uint64_t op, uint32_t desc,
                   const uint64_t* cursor, const uint64_t* block);
uint32_t van_h_dc_zva(VcpuAsm* vcpu, uint64_t va, uint64_t op, uint32_t unused,
                      const uint64_t* cursor, const uint64_t* block);
uint32_t van_h_ic_ivau(VcpuAsm* vcpu, uint64_t va, uint64_t op, uint32_t unused,
                       const uint64_t* cursor, const uint64_t* block);
// DC CVAC/CVAU/CIVAC after a read-TLB miss: translates the address (faults like
// a cache maintenance instruction) and fills the TLB.
uint32_t van_h_dc_va(VcpuAsm* vcpu, uint64_t va, uint64_t op, uint32_t unused,
                     const uint64_t* cursor, const uint64_t* block);
// Host address for an access described by desc (VAN_A_*), or an exit code
// below 4096. A page-crossing access returns the vCPU's bounce buffer (loads
// are copied in; stores are copied out by van_h_commit).
uint64_t van_h_addr(VcpuAsm* vcpu, uint64_t va, uint64_t op, uint32_t desc,
                    const uint64_t* cursor, const uint64_t* block);
void van_h_commit(VcpuAsm* vcpu);
void van_fp_stubs(void);
// Region helpers the trampolines call (region.cc; engine/README.md, Native units).
uint64_t van_rgn_fill_c(VcpuAsm* vcpu, uint64_t va, uint64_t desc);
uint64_t van_rgn_spw_c(VcpuAsm* vcpu, uint64_t va, uint64_t desc);
const struct RgnRec* van_rgn_resolve_c(VcpuAsm* vcpu, uint64_t target, uint64_t icslot, struct Binding* cur);
const uint64_t* van_rgn_link_resolve_c(VcpuAsm* vcpu, struct Binding* owner, uint64_t* slot);
}

enum Gid : uint16_t {
#define VAN_G(n) G_##n,
#include "gadget_list.inc"
#undef VAN_G
    G_COUNT
};
extern const void* const kGadgetAddr[G_COUNT];
#include "gadget_tables.inc"

inline uint64_t gaddr(Gid g) { return reinterpret_cast<uint64_t>(kGadgetAddr[g]); }

// ---- guest register slots (operand bytes) -----------------------------------
constexpr uint32_t kSlotSp = VAN_SLOT_SP;
constexpr uint32_t kSlotZero = VAN_SLOT_ZERO;
constexpr uint32_t kSlotSink = VAN_SLOT_SINK;
inline uint32_t rs(uint32_t n) { return n == 31 ? kSlotZero : n; }   // read, 31 = XZR
inline uint32_t rsp(uint32_t n) { return n; }                         // read, 31 = SP
inline uint32_t ws(uint32_t n) { return n == 31 ? kSlotSink : n; }   // write, 31 = XZR
inline uint32_t wsp(uint32_t n) { return n; }                         // write, 31 = SP

constexpr uint64_t kTagMask = 0x00ffffffffffffffull;
constexpr uint64_t kPageMask = ~uint64_t(VAN_GUEST_PAGE_SIZE - 1);
// Fails the gadgets' exact tag compare and the region probe's
// ((va - tag) + size - 1) >> 12 == 0 for every untagged va.
constexpr uint64_t kInvalidTag = VAN_RGN_TLB_INVALID;

// ---- TLB, links, call records -------------------------------------------------
struct TlbEntry {
    uint64_t tag;    // untagged page VA, or kInvalidTag
    uint64_t addend; // host = untagged VA + addend
};
static_assert(sizeof(TlbEntry) == 16);

struct Binding;
struct alignas(16) Link {
    const void* gadget;    // first gadget of the target, or van_g_unresolved
    const uint64_t* op;    // &target stream[0].op, or &self
    uint64_t target_pc;
    Link* self;
    uint64_t ninsn;        // target block's instruction count (budget)
    Block* owner;          // block whose stream refers to this link (null: sentinel or a binding's)
    Block* target;         // resolved target, or null
    Link* in_prev;         // target's incoming list
    Link* in_next;
    uint64_t bmode;        // exit link of a binding: the binding | the target's key mode; else 0
};
static_assert(sizeof(Link) == VAN_LK_SIZE);
static_assert(offsetof(Link, gadget) == VAN_LK_GADGET);
static_assert(offsetof(Link, op) == VAN_LK_OP);
static_assert(offsetof(Link, target_pc) == VAN_LK_PC);
static_assert(offsetof(Link, self) == VAN_LK_SELF);
static_assert(offsetof(Link, ninsn) == VAN_LK_NINSN);

struct alignas(16) BlRec {
    uint64_t ret_pc;
    Link* ret_link;
    Link target;
};
static_assert(offsetof(BlRec, ret_pc) == VAN_BL_RET_PC);
static_assert(offsetof(BlRec, ret_link) == VAN_BL_RET_LINK);
static_assert(offsetof(BlRec, target) == VAN_BL_LINK);

struct alignas(16) BlrRec {
    uint64_t ret_pc;
    Link* ret_link;
    uint64_t rn;
    uint64_t reserved;
};
static_assert(offsetof(BlrRec, rn) == VAN_BLR_RN);

struct PcLink {  // return ring and indirect table entries
    uint64_t pc;
    Link* link;
};
static_assert(sizeof(PcLink) == 16);

// Key modes of blocks (the cache key is pc | mode).
constexpr uint64_t kModeStep = 1;  // one-instruction blocks for van_run_step
constexpr uint64_t kModeExit = 2;  // exit blocks of native units: never a head, end before a covered word
inline Binding* link_binding(const Link* l) { return reinterpret_cast<Binding*>(l->bmode & ~uint64_t(63)); }
inline uint64_t link_mode(const Link* l) { return l->bmode & 3; }

// ---- per-vCPU block read by the gadgets (x25) -------------------------------------
// Region return ring entry (native units; engine/README.md, Native units).
struct RgnRingEntry {
    uint64_t pc;          // guest return pc (canonical), or VAN_RGN_NO_PC
    const void* host;     // host return address in unit code
    void* binding;        // the caller's binding
    uint64_t reserved;
};
static_assert(sizeof(RgnRingEntry) == VAN_RGN_RR_SIZE);
static_assert(offsetof(RgnRingEntry, pc) == VAN_RGN_RR_PC);
static_assert(offsetof(RgnRingEntry, host) == VAN_RGN_RR_HOST);
static_assert(offsetof(RgnRingEntry, binding) == VAN_RGN_RR_BINDING);

// The 1 KiB alignment is the region ring's: its top pointer wraps inside it.
struct alignas(1024) VcpuAsm {
    uint32_t pending;           // atomic (VAN_PENDING_*)
    uint32_t ring_top;
    TlbEntry* rtlb;
    TlbEntry* wtlb;
    int64_t budget;
    PcLink* itab;
    const uint64_t* exit_cursor;
    const uint64_t* exit_block;
    Link* exit_link;
    uint64_t exit_raw;
    uint64_t nzcv_spill;
    van_cpu_state* state;
    const van_precompiled_env* pre_env;  // argument of precompiled code
    uint64_t spw_va;            // region SP window: untagged page VA, or VAN_RGN_TLB_INVALID
    uint64_t spw_addend;
    uint64_t reserved[2];
    PcLink ring[VAN_RING_ENTRIES];
    // Region area (native units): read and written by region code and its
    // tails. Unused until units are registered.
    uint64_t rgn_spill[16];     // trampolines: host x0-x15
    RgnRingEntry* rr_top;       // the region ring's current top entry
    const void* ntab;           // native target table of the selected address space
    uint64_t rgn_lr;            // trampolines: saved x30, x16, x17
    uint64_t rgn_x16;
    uint64_t rgn_x17;
    uint32_t rgn_flags;         // bit 0: guest V registers live in host registers (phase 2)
    uint32_t rgn_reserved0;
    uint64_t rgn_reserved1[10];
    uint64_t rgn_stat[VAN_RGN_STATS];
    uint64_t rgn_reserved2[8];
    const void* rh[VAN_RGN_RH_COUNT];  // tails unit code branches to (VAN_RGN_RH_*)
    uint64_t rgn_reserved3[16];
    RgnRingEntry rr[VAN_RGN_RR_ENTRIES];
};
static_assert(offsetof(VcpuAsm, pending) == VAN_VC_PENDING);
static_assert(offsetof(VcpuAsm, ring_top) == VAN_VC_RING_TOP);
static_assert(offsetof(VcpuAsm, rtlb) == VAN_VC_RTLB);
static_assert(offsetof(VcpuAsm, wtlb) == VAN_VC_WTLB);
static_assert(offsetof(VcpuAsm, budget) == VAN_VC_BUDGET);
static_assert(offsetof(VcpuAsm, itab) == VAN_VC_ITAB);
static_assert(offsetof(VcpuAsm, exit_cursor) == VAN_VC_EXIT_CURSOR);
static_assert(offsetof(VcpuAsm, exit_block) == VAN_VC_EXIT_BLOCK);
static_assert(offsetof(VcpuAsm, exit_link) == VAN_VC_EXIT_LINK);
static_assert(offsetof(VcpuAsm, exit_raw) == VAN_VC_EXIT_RAW);
static_assert(offsetof(VcpuAsm, nzcv_spill) == VAN_VC_NZCV_SPILL);
static_assert(offsetof(VcpuAsm, state) == VAN_VC_STATE);
static_assert(offsetof(VcpuAsm, pre_env) == VAN_VC_PRE_ENV);
static_assert(offsetof(VcpuAsm, ring) == VAN_VC_RING);
static_assert(offsetof(VcpuAsm, spw_va) == VAN_RGN_VC_SPW_VA);
static_assert(offsetof(VcpuAsm, spw_addend) == VAN_RGN_VC_SPW_ADDEND);
static_assert(offsetof(VcpuAsm, rgn_spill) == VAN_RGN_VC_RGN_SPILL);
static_assert(offsetof(VcpuAsm, rr_top) == VAN_RGN_VC_RR_TOP);
static_assert(offsetof(VcpuAsm, ntab) == VAN_RGN_VC_NTAB);
static_assert(offsetof(VcpuAsm, rgn_lr) == VAN_RGN_VC_RGN_LR);
static_assert(offsetof(VcpuAsm, rgn_x16) == VAN_RGN_VC_RGN_X16);
static_assert(offsetof(VcpuAsm, rgn_x17) == VAN_RGN_VC_RGN_X17);
static_assert(offsetof(VcpuAsm, rgn_flags) == VAN_RGN_VC_RGN_FLAGS);
static_assert(offsetof(VcpuAsm, rgn_stat) == VAN_RGN_VC_RGN_STAT);
static_assert(offsetof(VcpuAsm, rh) == VAN_RGN_VC_RH);
static_assert(offsetof(VcpuAsm, rr) == VAN_RGN_VC_RR);
static_assert(sizeof(VcpuAsm) == VAN_VC_ASM_SIZE);

// ---- profile and precompiled code ------------------------------------------------
// One profile entry per distinct block (content hash, words, file identity).
// Entries live as long as the engine: the count gadget of every block with
// that key increments `count` through a pointer baked into its stream.
struct ProfEntry {
    uint64_t count = 0;  // written by the count gadget (plain add), read relaxed
    uint64_t hash = 0;
    uint64_t file_id = 0;
    uint64_t file_off = 0;
    uint32_t nwords = 0;
    std::unique_ptr<uint32_t[]> words;
};

// A precompiled-code registration (copied from van_precompiled_block).
struct PreReg {
    uint64_t handle = 0;
    std::vector<uint32_t> words;
    std::vector<van_precompiled_fn> entries;
    void* ctx = nullptr;
    bool live = true;  // aux_mu
};

// A declared file mapping of an address space: [start, end) maps file `id`
// at `off` (the offset of start).
struct FileRange {
    uint64_t end;
    uint64_t id;
    uint64_t off;
};

uint64_t code_hash(const uint32_t* words, size_t n);
// SHA-256 (FIPS 180-4) of n bytes (region.cc; van_unit_digest is its first 16 bytes).
void sha256(const void* data, size_t n, uint8_t out[32]);

// What a new block starts with: its profile counter and its precompiled
// entry (block_head looks both up for the block's words; takes aux_mu).
struct BlockHead {
    ProfEntry* prof = nullptr;
    const PreReg* pre = nullptr;
    van_precompiled_fn fn = nullptr;
    void* ctx = nullptr;
    uint64_t pre_gen = 0;
};
void block_head(van_engine* e, const van_aspace* as, uint64_t pc, const uint32_t* words, uint32_t n,
                BlockHead* out);

// ---- translated blocks ------------------------------------------------------------
// What a copy of a block (clone_block) rewrites: its records, and the stream
// words that hold a record's address (shifted, with low bits kept).
struct RelRec {
    uint32_t off;      // offset in the records
    uint32_t ret_off;  // Bl/Blr: offset of the return link record
    uint8_t kind;      // Tx::RecKind
};
struct RelFix {
    uint32_t word;     // stream word
    uint32_t rec_off;  // offset of the record it holds
    uint8_t shift;
};

// One allocation per block: [Block][pad][Block*][stream][records][exits]
// [slot_start][relocations].
struct UnitRec;
struct Block {
    uint64_t pc = 0;
    uint64_t key = 0;            // cache key: pc | mode (kModeStep, kModeExit)
    uint32_t ninsn = 0;
    bool dead = false;           // killed (or never cached); freed after a grace period
    bool verify = false;         // TLB flushed: check the page's mapping before entering
    bool tmpl = false;           // the copy source of its key and host page (van_engine::templates)
    van_aspace* as = nullptr;
    uintptr_t host_page = 0;     // host address of the code page (frame identity)
    uint64_t code_gen = 0;       // van_engine::code_gen of host_page when the code was read
    uint64_t retire_gen = 0;     // van_engine::gen when it died
    uint32_t bytes = 0;          // memory it accounts for in the translation cache (the allocation)
    uint32_t nwords = 0;
    uint64_t* stream = nullptr;  // pairs {gadget, op} and data words
    // its index in van_engine::frames[host_page] and van_aspace::pages[its
    // page] while it is published (O(1) removal)
    uint32_t frame_idx = 0, page_idx = 0;
    Link self{};                 // canonical entry (ring, table and resolve use it)
    Link** exits = nullptr;      // links owned by this block
    uint32_t nexits = 0;
    uint32_t nslots = 0;
    Link* in_head = nullptr;     // incoming direct links
    const uint16_t* slot_start = nullptr;  // per instruction: first stream word
    uint8_t* recs = nullptr;               // the records
    const RelRec* rel_recs = nullptr;
    const RelFix* rel_fixes = nullptr;
    uint32_t nrecs = 0, nfixes = 0;
    const PreReg* pre = nullptr;  // registration whose code the block enters (null: none)
    uint64_t pre_gen = 0;         // van_engine::pre_gen when that registration was looked up
    // Native units: a head block (rgn_enter) enters rgn_unit through its
    // binding, held at stream word rgn_word (bound at publication, mutex held).
    const UnitRec* rgn_unit = nullptr;
    Binding* rgn = nullptr;
    uint32_t rgn_word = 0;
    uint32_t rgn_idx = 0;         // its index in the binding's head list
    uint64_t rgn_gen = 0;         // van_engine::rgn_gen when the frame's unit was looked up
};

// The keys of the block maps: a space's blocks by cache key, the copy
// sources by cache key and host code page.
inline uint64_t template_key(uint64_t key, uintptr_t host_page) {
    return key ^ (uint64_t(host_page) * 0x9e3779b97f4a7c15ull);
}
inline uint64_t key_of_block(const Block* b) { return b->key; }
inline uint64_t key_of_template(const Block* b) { return template_key(b->key, b->host_page); }

// A block map's slots: one atomic pointer each (null: empty), a power of two.
struct BlockTable {
    size_t mask = 0;
    unsigned bits = 0;
    std::atomic<Block*>* slots = nullptr;
    static BlockTable* make(size_t cap) {
        auto* t = new BlockTable;
        t->mask = cap - 1;
        while ((size_t(1) << t->bits) < cap) t->bits++;
        t->slots = new std::atomic<Block*>[cap]();
        return t;
    }
    static void destroy(BlockTable* t) {
        if (!t) return;
        delete[] t->slots;
        delete t;
    }
    size_t home(uint64_t key) const { return size_t((key * 0x9e3779b97f4a7c15ull) >> (64 - bits)) & mask; }
};

// A map from a key to a block whose key is KeyOf(block): open addressing
// with linear probing in a power-of-two table at most half full, deletion
// by backward shift (no tombstones), no allocation per entry. Changes hold
// the engine mutex. find_unlocked() runs beside them on a vCPU between its
// quiescent points: it returns only a block that was in the map during its
// probe, and may miss one that a concurrent deletion moves. A table the map
// replaces (growth, clear) stays allocated until take_retired() hands it to
// the caller, who frees it once no reader can still probe it.
template <uint64_t (*KeyOf)(const Block*)>
class BlockMap {
public:
    BlockMap() = default;
    BlockMap(const BlockMap&) = delete;
    BlockMap& operator=(const BlockMap&) = delete;
    ~BlockMap() {
        BlockTable::destroy(t_.load(std::memory_order_relaxed));
        for (BlockTable* t : retired_) BlockTable::destroy(t);
    }
    // Engine mutex held: exact.
    Block* find(uint64_t key) const {
        const BlockTable* t = t_.load(std::memory_order_relaxed);
        if (!t) return nullptr;
        for (size_t i = t->home(key);; i = (i + 1) & t->mask) {
            Block* b = t->slots[i].load(std::memory_order_relaxed);
            if (!b) return nullptr;
            if (KeyOf(b) == key) return b;
        }
    }
    // Without the mutex (see above). A block it returns is allocated while
    // the reader is between quiescent points; whether it is live, the
    // reader learns from the block's self link.
    Block* find_unlocked(uint64_t key) const { return probe_unlocked(table_unlocked(), key); }
    // find_unlocked() in its two steps, for an interleaving point between
    // them: the table, then a probe of it (the table stays allocated while
    // the reader is between quiescent points, also once it is replaced).
    const BlockTable* table_unlocked() const { return t_.load(std::memory_order_acquire); }
    static Block* probe_unlocked(const BlockTable* t, uint64_t key) {
        if (!t) return nullptr;
        size_t i = t->home(key);
        for (size_t n = 0; n <= t->mask; ++n, i = (i + 1) & t->mask) {
            Block* b = t->slots[i].load(std::memory_order_acquire);
            if (!b) return nullptr;
            if (KeyOf(b) == key) return b;
        }
        return nullptr;
    }
    // Adds b under KeyOf(b) unless that key is there; returns whether it did.
    bool insert(Block* b) {
        const uint64_t key = KeyOf(b);
        BlockTable* t = t_.load(std::memory_order_relaxed);
        if (!t || 2 * (n_ + 1) > t->mask + 1) t = grow(t);
        size_t i = t->home(key);
        for (Block* x; (x = t->slots[i].load(std::memory_order_relaxed)); i = (i + 1) & t->mask)
            if (KeyOf(x) == key) return false;
        t->slots[i].store(b, std::memory_order_release);
        n_++;
        return true;
    }
    bool erase(uint64_t key) {
        BlockTable* t = t_.load(std::memory_order_relaxed);
        if (!t) return false;
        size_t i = t->home(key);
        for (;; i = (i + 1) & t->mask) {
            Block* x = t->slots[i].load(std::memory_order_relaxed);
            if (!x) return false;
            if (KeyOf(x) == key) break;
        }
        // backward shift: move up every later entry of the run whose home
        // is not cyclically in (i, j]
        for (size_t j = i;;) {
            j = (j + 1) & t->mask;
            Block* x = t->slots[j].load(std::memory_order_relaxed);
            if (!x) break;
            const size_t k = t->home(KeyOf(x));
            if (i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue;
            t->slots[i].store(x, std::memory_order_release);
            i = j;
        }
        t->slots[i].store(nullptr, std::memory_order_release);
        n_--;
        return true;
    }
    // Empties the map: its table is unpublished first, then f sees every
    // block it held; the table is retired.
    template <class F>
    void clear(F&& f) {
        BlockTable* t = t_.exchange(nullptr, std::memory_order_acq_rel);
        n_ = 0;
        if (!t) return;
        for (size_t i = 0; i <= t->mask; ++i)
            if (Block* b = t->slots[i].load(std::memory_order_relaxed)) f(b);
        retired_.push_back(t);
    }
    void clear() {
        clear([](Block*) {});
    }
    size_t size() const { return n_; }
    bool empty() const { return n_ == 0; }
    template <class F>
    void for_each(F&& f) const {
        const BlockTable* t = t_.load(std::memory_order_relaxed);
        if (!t) return;
        for (size_t i = 0; i <= t->mask; ++i)
            if (Block* b = t->slots[i].load(std::memory_order_relaxed)) f(KeyOf(b), b);
    }
    // The tables replaced since the last call, for the caller to free.
    void take_retired(std::vector<BlockTable*>* out) {
        out->insert(out->end(), retired_.begin(), retired_.end());
        retired_.clear();
    }
    bool has_retired() const { return !retired_.empty(); }

private:
    BlockTable* grow(BlockTable* old) {
        BlockTable* t = BlockTable::make(old ? 2 * (old->mask + 1) : 64);
        if (old)
            for (size_t i = 0; i <= old->mask; ++i)
                if (Block* b = old->slots[i].load(std::memory_order_relaxed)) {
                    size_t j = t->home(KeyOf(b));
                    while (t->slots[j].load(std::memory_order_relaxed)) j = (j + 1) & t->mask;
                    t->slots[j].store(b, std::memory_order_relaxed);
                }
        t_.store(t, std::memory_order_release);
        if (old) retired_.push_back(old);
        return t;
    }
    std::atomic<BlockTable*> t_{nullptr};
    size_t n_ = 0;
    std::vector<BlockTable*> retired_;
};

inline Block* block_of_stream(const uint64_t* stream) {
    return reinterpret_cast<Block* const*>(stream)[-1];
}
// Guest PC of the instruction whose entry ends at cursor (x21).
uint64_t pc_of(const uint64_t* block_stream, const uint64_t* cursor);

// ---- decoder ----------------------------------------------------------------------
enum class FormStatus : uint8_t { Impl, Unimpl, Undef };
struct FieldDesc {
    const char* name;
    uint8_t lsb;
    uint8_t width;
};
struct Tx;
using EmitFn = bool (*)(Tx&, uint32_t);
struct FormDesc {
    const char* name;
    const char* cls;
    FormStatus status;
    uint32_t mask;
    uint32_t value;
    EmitFn emit;
    uint16_t field0;
    uint16_t nfields;
};
#include "decode_table.inc"

// FP/SIMD passthrough descriptors (gen/a64_fpsimd.py via the gadget generator):
// a role names a register field (lsb, width), how its value becomes an
// operand byte (kind: 1 V register, 2 general read, 3 general write, 4 base
// with SP, 5 post-index register) and which byte (0..3) it fills.
struct FpRole {
    uint8_t lsb, width, kind, byte;
};
struct FpInfo {
    FormId form;
    Gid fam;          // generic family gadget, or G_COUNT (form-specific emitter)
    uint32_t first;   // stub keys kFpKeys[first, first + count); stub i = key i
    uint32_t count;
    uint32_t regmask; // bits excluded from the key
    uint8_t nregs;    // structure loads/stores: registers in the list
    uint8_t flags;    // writes NZCV
    FpRole roles[4];
};
#include "fp_tables.inc"

// The first form that matches insn, or null (unallocated).
const FormDesc* decode(uint32_t insn);
inline FormId form_id(const FormDesc* f) { return FormId(f - kForms); }
inline uint32_t form_field(const FormDesc* f, uint32_t insn, const char* name, bool* found);

// DecodeBitMasks of the architecture. Returns false for reserved encodings.
bool decode_bit_masks(uint32_t n, uint32_t imms, uint32_t immr, bool immediate,
                      unsigned datasize, uint64_t* wmask, uint64_t* tmask);

// ---- translator -------------------------------------------------------------------
// Builds one block. Emitters append stream entries; records (links and call
// records) are laid out after the stream when the block is finalized.
struct Tx {
    van_engine* e = nullptr;
    // the selected address space: written under the engine mutex (by the
    // owner, or by a destroy of the space on another thread while the
    // owner is outside van_run), read by the owner without it
    std::atomic<van_aspace*> as{nullptr};
    uint64_t start_pc = 0;
    const uint8_t* page = nullptr;  // host address of the code page
    uint32_t max_insns = 0;
    const uint16_t* stop = nullptr;  // exit block: the unit's entries (the block ends before one)

    uint64_t pc = 0;   // current instruction
    uint32_t idx = 0;  // its index in the block
    Gid last_gid = G_COUNT;  // the gadget appended last, at word last_at
    size_t last_at = 0;
    Gid first_gid = G_COUNT;  // the first gadget appended since first_at was reset
    size_t first_at = SIZE_MAX;
    uint32_t nemit = 0;       // gadgets appended
    // Records the gadget about to be appended at w.size().
    void note(Gid g) {
        gpos.push_back({uint32_t(w.size()), g});
        if (first_at == SIZE_MAX) {
            first_at = w.size();
            first_gid = g;
        }
        last_gid = g;
        last_at = w.size();
        nemit++;
    }
    bool ended = false;
    const FormDesc* form = nullptr;  // form of the instruction being emitted

    std::vector<uint64_t> w;
    std::vector<uint16_t> slot_start;
    // Where each gadget of the stream is and which it is, in stream order
    // (data words follow their gadget's operand).
    struct GPos {
        uint32_t at;
        Gid g;
    };
    std::vector<GPos> gpos;
    // The words read so far, from start_pc on; a block never leaves its
    // page. In the Tx, not on the heap: one more allocation per translation
    // made engine-bench's process-level slow mode common on an M2 Max.
    uint32_t code[VAN_GUEST_PAGE_SIZE / 4];
    uint32_t ncode = 0;
    enum RecKind : uint8_t { kLink, kBl, kBlr };
    struct Rec {
        RecKind kind;
        uint64_t pc;    // link target / call return pc
        uint64_t a;     // Bl: target pc; Blr: rn slot
        uint32_t ret;   // Bl/Blr: index of the return link record
        uint32_t off = 0;  // offset in the records (finalization)
    };
    std::vector<Rec> recs;
    struct Fix {
        uint32_t word;
        uint32_t rec;
        uint32_t shift;
        uint64_t low;
    };
    std::vector<Fix> fixes;

    // The instruction word at p (in the page, at or after start_pc). Each
    // word is read from the page once, with one single-copy-atomic load, so
    // every decision about an instruction sees the same encoding even while
    // another thread rewrites it.
    uint32_t fetch(uint64_t p);
    // Instruction k positions after the current one, if it is in the block.
    bool peek(uint32_t k, uint32_t* insn);
    // Move to the next instruction inside a fused group.
    void next_insn();
    void emit(Gid g, uint64_t op);
    void data(uint64_t a, uint64_t b = 0);
    uint32_t link(uint64_t target);
    uint32_t bl_rec(uint64_t ret_pc, uint64_t target);
    uint32_t blr_rec(uint64_t ret_pc, uint32_t rn_slot);
    // Operand (or data word) = (address of record << shift) | low.
    void emit_rec(Gid g, uint32_t rec, uint32_t shift, uint64_t low);
    void data_rec(uint32_t rec, uint64_t second);
    void emit_const(uint32_t slot, uint64_t value);
    void exit_insn(uint32_t kind, uint32_t flags, uint32_t insn);
    void goto_pc(uint64_t target);  // block end with a direct link
};

// Translates the block at pc without engine locks (the caller publishes it).
// On an instruction-fetch problem returns null and fills *exit
// (PageFault/PcAlignment). Aborts the process when memory runs out.
// max_insns 0 selects the engine's max_block_insns. A block with a head
// (every block but single-step ones) starts with the profile counter and the
// precompiled-code call when the engine has them for its words.
// mode kModeExit makes an exit block (no head; it ends before the next
// word of the page its unit covers); region false makes no region head.
Block* translate_block(van_engine* e, van_aspace* as, van_cpu* c, uint64_t pc, van_exit* exit,
                       uint32_t max_insns = 0, bool head = true, const van_page* code = nullptr,
                       uint64_t mode = 0, bool region = true);
// A copy of the live block src for the address space as, whose PC maps the
// same host code page (engine mutex held): the same stream with its own
// records, unresolved links, no head of its own (src's counter and
// precompiled entry) and code generation code_gen.
Block* clone_block(van_aspace* as, van_cpu* c, const Block* src, uint64_t code_gen);
void free_block(Block* b);
[[noreturn]] void out_of_memory(const char* what);

void free_binding(Binding* b);

// Retired blocks, bindings and block map tables a vCPU frees after it drops
// the mutex.
struct Freeable {
    std::vector<Block*> blocks;
    std::vector<BlockTable*> tables;
    std::vector<Binding*> bindings;
    bool empty() const { return blocks.empty() && tables.empty() && bindings.empty(); }
    void free_all() {
        for (Block* b : blocks) free_block(b);
        for (BlockTable* t : tables) BlockTable::destroy(t);
        for (Binding* b : bindings) free_binding(b);
        blocks.clear();
        tables.clear();
        bindings.clear();
    }
};

// ---- native units (region.cc) -------------------------------------------------------
// A registered unit: the embedder's description, copied.
struct UnitRec {
    van_unit u{};
    uint64_t handle = 0;
    bool live = true;  // aux_mu
};
struct UnitReg {
    uint64_t handle = 0;
    std::vector<std::unique_ptr<UnitRec>> units;
    bool live = true;
};
// The engine's per-frame record of which unit matches a host code page.
struct FrameRec {
    uint64_t code_gen = 0;  // the bucket's code generation the bytes were read under
    uint64_t rgn_gen = 0;   // van_engine::rgn_gen when it was made
    const UnitRec* unit = nullptr;
};
// Entry record: {native entry, binding}, immutable, owned by the binding.
struct alignas(16) RgnRec {
    const void* entry;
    Binding* binding;
};
static_assert(sizeof(RgnRec) == VAN_RGN_REC_SIZE && offsetof(RgnRec, binding) == VAN_RGN_REC_BINDING);
// Native target table entry {pc, record}.
struct NtEntry {
    uint64_t pc;
    const RgnRec* rec;
};
static_assert(sizeof(NtEntry) == 16);
struct BindingPriv;
// A unit bound in an address space at a page (region code's x27). The
// header is read by region code; link slots, IC slots and exit links follow.
struct alignas(64) Binding {
    uint64_t va;              // BND_VA: untagged page VA
    const void* code;         // BND_CODE
    const uint16_t* entries;  // BND_ENTRIES
    const UnitRec* unit;      // BND_UNIT
    BindingPriv* priv;        // engine-private (mutex)
    uint64_t retire_gen;      // van_engine::gen when it was killed
    uint64_t reserved[10];
    uint64_t* slot(uint32_t k) {
        return reinterpret_cast<uint64_t*>(reinterpret_cast<uint8_t*>(this) + VAN_RGN_BND_SLOTS + 16 * k);
    }
    Link* exit(uint32_t nslots, uint32_t e) {
        return reinterpret_cast<Link*>(reinterpret_cast<uint8_t*>(this) + VAN_RGN_BND_SLOTS + 16 * nslots +
                                       VAN_LK_SIZE * e);
    }
};
static_assert(sizeof(Binding) == VAN_RGN_BND_SLOTS);
static_assert(offsetof(Binding, va) == VAN_RGN_BND_VA && offsetof(Binding, code) == VAN_RGN_BND_CODE);
static_assert(offsetof(Binding, entries) == VAN_RGN_BND_ENTRIES && offsetof(Binding, unit) == VAN_RGN_BND_UNIT);

// The unit matching the host code page `host` (frame cache; aux_mu inside),
// for a translation that read the bucket's code generation code_gen; *gen
// gets the registration generation it is valid for. Null: none.
const UnitRec* rgn_match(van_engine* e, van_cpu* c, const void* host, uint64_t code_gen, uint64_t* gen);
// The binding of unit u at page_va of as for frame (mutex held): found or made.
Binding* rgn_bind(van_engine* e, van_cpu* c, van_aspace* as, uint64_t page_va, uintptr_t frame, const UnitRec* u);
// Head block b joins / leaves its binding's head list (mutex held).
void rgn_attach(Binding* bd, Block* b);
void rgn_detach(Block* b);
// Kills a binding (mutex held): its slots, the slots and table entries that
// lead into it, its exit links and head blocks; retires it and posts the
// internal kill bit to the vCPUs that have its space selected.
void rgn_kill(van_engine* e, Binding* b);
// Every binding of as whose page is in [lo, hi) (mutex held).
void rgn_kill_range(van_engine* e, van_aspace* as, uint64_t lo, uint64_t hi);
// The frame cache's entries of the frames in [first, last] (host page
// addresses; aux_mu held, in the same hold as the raise of their buckets'
// code generations, so a lookup that read a raised generation finds them gone).
void rgn_forget_frames(van_engine* e, uintptr_t first, uintptr_t last);
// Every binding whose frame is in [first, last] (host page addresses, mutex held).
void rgn_kill_frames(van_engine* e, uintptr_t first, uintptr_t last);
// The native table entry for pc, after the dispatcher entered head block b
// in the gadget table (mutex held).
void rgn_table_enter(van_cpu* c, Block* b, uint64_t pc);
// The region ring emptied, its top at the first entry (the owner, or a vCPU
// that is not running).
void rgn_ring_clear(van_engine* e, VcpuAsm* a);
// The SP window dropped (every flush of a bank of the vCPU, every selection).
void rgn_spw_drop(VcpuAsm* a);
// The engine's region state at creation, and its teardown (no vCPU or space left).
void rgn_init(van_engine* e);
void rgn_destroy(van_engine* e);
bool rgn_binding_dead(const Binding* b);
// The tails of the engine's map into a vCPU block (VAN_RGN_RH_*).
void rgn_fill_tails(van_engine* e, VcpuAsm* a);

// The engine mutex. Its critical sections are short (a publication, a kill,
// a link patch): the dispatcher holds it once per new block, and only tries
// it (try_lock, never waiting) to patch the link to a block it found without
// it. A contended lock first spins a bounded while (reading a hint of
// whether it is held, then trying it) before it sleeps in the std::mutex
// underneath: a sleep and its wake-up cost more than most holds.
class EngineMutex {
public:
    void lock() {
        for (unsigned i = 0; i < kSpins; ++i) {
            if (!held_.load(std::memory_order_relaxed) && m_.try_lock()) {
                held_.store(true, std::memory_order_relaxed);
                return;
            }
            __asm__ volatile("isb" ::: "memory");  // spin hint; no access to the lock's line
        }
        m_.lock();
        held_.store(true, std::memory_order_relaxed);
    }
    bool try_lock() {
        if (!m_.try_lock()) return false;
        held_.store(true, std::memory_order_relaxed);
        return true;
    }
    void unlock() {
        held_.store(false, std::memory_order_relaxed);
        m_.unlock();
    }

private:
    static constexpr unsigned kSpins = 128;
    std::mutex m_;
    std::atomic<bool> held_{false};  // a hint for spinners only
};
using EngineLock = std::unique_lock<EngineMutex>;

// Interleaving points for the race tests. Only van_engine_hooked, a test
// target built from these sources with VAN_ENGINE_TEST_HOOKS, has the hook
// and calls it; in van_engine VAN_TEST_POINT expands to nothing. The hook
// runs on the vCPU's thread with no engine lock held and under the guest's
// FPCR, like a provider call; kCodeKilled runs on the invalidating thread
// with the engine mutex held and no vCPU.
#if defined(VAN_ENGINE_TEST_HOOKS)
enum class TestPoint : uint32_t {
    kCodeGenRead,  // translate_block: the page's code generation is read, its code not yet
    kTranslated,   // acquire: a translation is made and not yet published or discarded
    kIcIvau,       // IC IVAU: its page is translated, its translations not yet killed
    kIcIvauDone,   // IC IVAU: its translations are killed, the instruction not yet retired
    kBlockTableRead,  // select_block: the space's block table is read without the mutex, not yet probed
    kFoundUnlocked,   // enter_found: a live block found without the mutex, which it could not
                      // take, before the retire generation is read (the quiescent point)
    kCodeKilled,      // kill_code_host: the pages' code generations are raised and their blocks
                      // killed, their bindings not yet (va: the first host page)
    kRgnLookedUp,     // region resolvers: the target's unit is looked up without the mutex,
                      // not yet checked under it (va: the target)
};
using TestHook = void (*)(TestPoint point, van_cpu* c, uint64_t va);
extern std::atomic<TestHook> test_hook;
#define VAN_TEST_POINT(point, cpu, va)                                                  \
    do {                                                                                \
        if (::van::TestHook h_ = ::van::test_hook.load(std::memory_order_acquire))      \
            h_(::van::TestPoint::point, (cpu), (va));                                   \
    } while (0)
#else
#define VAN_TEST_POINT(point, cpu, va) \
    do {                               \
    } while (0)
#endif

// Code generations: one counter per bucket of host pages, bumped (engine
// mutex held) whenever translations read from those pages are invalidated. A
// translation made without the mutex is cached only if its bucket did not
// change meanwhile.
constexpr size_t kCodeGenBuckets = 256;
inline size_t code_bucket(uintptr_t host_page) {
    return (host_page >> VAN_GUEST_PAGE_SHIFT) & (kCodeGenBuckets - 1);
}

// ESR_EL1 syndromes.
constexpr uint64_t kEsrIl = 1ull << 25;
inline uint64_t esr_ec(uint32_t ec) { return (uint64_t(ec) << 26) | kEsrIl; }
constexpr uint32_t kEcUnknown = 0x00, kEcSvc = 0x15, kEcIabt = 0x20, kEcPcAlign = 0x22,
                   kEcDabt = 0x24, kEcSpAlign = 0x26, kEcBrk = 0x3c;
constexpr uint32_t kFscTranslationL3 = 0x07, kFscPermissionL3 = 0x0f, kFscAlignment = 0x21;

// Exclusive monitor in the register file (van_cpu_state.engine_reserved).
struct Monitor {
    uint64_t va;    // untagged guest VA
    uint64_t host;  // host address
    uint64_t size;  // bytes; 0 = open (no reservation)
    uint64_t val[2];
};
inline Monitor* monitor(van_cpu_state* st) { return reinterpret_cast<Monitor*>(st->engine_reserved); }
inline void monitor_clear(van_cpu_state* st) { monitor(st)->size = 0; }

}  // namespace van

// ---- objects behind the C API ---------------------------------------------------------
//
// Reclamation: a killed block is retired with generation ++gen, after it is
// unpublished from everything a vCPU reads without the mutex (the block maps,
// the indirect table, links and its self link), and freed once every vCPU
// inside van_run has passed a quiescent point since (qgen >= its
// retire_gen); a block map table the map replaced is retired the same way.
// A vCPU passes one each time it selects a block to enter; at that point it
// refers only to live blocks (or ones retired after it) and clears its own
// return ring if anything was retired since its previous one. Without the
// mutex (a run's first block, a published block found without it) it marks
// itself running, then reads gen (both sequentially consistent, so a
// concurrent free either saw it running with its old qgen or retired
// nothing it can still reach), checks that the block it enters is still
// live, and clears its ring if gen moved. Between its quiescent points a
// vCPU may read the block maps without the mutex: what it finds there was
// retired, if at all, after its last one. Only the owner writes a vCPU's
// ring; a vCPU outside van_run refers to nothing (its ring is cleared before
// it runs again).
struct van_engine {
    van_engine_config cfg{};
    van::EngineMutex mu;  // translation caches, links, lists, generations
    std::unordered_map<uintptr_t, std::vector<van::Block*>> frames;  // host code page -> blocks
    std::vector<van_cpu*> cpus;
    std::vector<van_aspace*> spaces;
    van::Link sentinel{};  // unresolved link with pc ~0 for empty ring/table entries
    uint64_t next_asid = 1;
    uint64_t use_clock = 0;                // stamps of address spaces selected or left
    std::atomic<uint64_t> gen{0};          // retire generation (written under the mutex)
    std::vector<van::Block*> dead;         // retired, in retire order, not yet freed
    std::atomic<size_t> ndead{0};          // dead and dead_tables entries, readable without the mutex
    size_t live_bytes = 0;                 // translation cache (all address spaces)
    // blocks killed in spaces that stay (van_engine_blocks_invalidated();
    // written under the mutex, read on any thread)
    std::atomic<uint64_t> blocks_invalidated{0};
    std::atomic<uint64_t> code_gen[van::kCodeGenBuckets]{};
    // One live block per (cache key, host code page), which another address
    // space mapping that page at that PC copies instead of translating
    // (clone_block); the first one published stays until it is killed.
    van::BlockMap<van::key_of_template> templates;
    // block map tables replaced, in retire order, not yet freed (each with
    // the generation it was retired with)
    std::vector<std::pair<uint64_t, van::BlockTable*>> dead_tables;

    // Profile, precompiled registrations and the address spaces' file maps.
    // Translation reads them without mu; lock order mu before aux_mu.
    std::mutex aux_mu;
    bool profile = false;                              // VAN_ENGINE_F_PROFILE (immutable)
    std::deque<van::ProfEntry> prof;                   // append-only, stable addresses
    std::unordered_map<uint64_t, std::vector<uint32_t>> prof_index;  // key hash -> indices
    std::vector<std::unique_ptr<van::PreReg>> pre_regs;  // freed with the engine
    // content hash of words[i..n) -> (registration, i) for every entry i
    std::unordered_map<uint64_t, std::vector<std::pair<van::PreReg*, uint32_t>>> pre_index;
    uint64_t next_pre_handle = 1;
    std::atomic<size_t> pre_live{0};  // live registrations: translation skips the lookup at 0
    std::atomic<uint64_t> pre_gen{0}; // bumped by every unregistration

    // Native units (region.cc). Registrations, their index and the frame
    // cache are under aux_mu; bindings under mu.
    std::atomic<int> rgn_map{-1};       // VAN_UNIT_MAP_* fixed by the first registration
    std::atomic<uint64_t> rgn_gen{0};   // bumped by every (un)registration
    std::atomic<size_t> rgn_live{0};    // live units: translation skips the frame lookup at 0
    std::vector<std::unique_ptr<van::UnitReg>> rgn_regs;
    std::unordered_multimap<uint64_t, van::UnitRec*> rgn_index;  // van_code_hash of the page -> unit
    std::unordered_map<uintptr_t, van::FrameRec> rgn_frames;     // frame cache (entries go with their frame's code)
    uint64_t next_unit_handle = 1;
    std::unordered_map<uintptr_t, std::vector<van::Binding*>> rgn_frame_bindings;  // frame -> bindings (mu)
    std::vector<van::Binding*> rgn_dead;  // retired bindings, in retire order (mu)
    van::NtEntry* rgn_empty_ntab = nullptr;  // VC_NTAB of spaces without a table
    van::Binding rgn_dummy{};             // the binding of empty region ring entries
};

struct van_aspace {
    van_engine* e = nullptr;
    van_mmu_ops ops{};
    void* ctx = nullptr;
    uint64_t asid = 0;
    van::BlockMap<van::key_of_block> blocks;  // key: pc | mode
    std::unordered_map<uint64_t, std::vector<van::Block*>> pages;  // untagged guest page -> blocks
    van::PcLink* itab = nullptr;                      // VAN_ITAB_ENTRIES
    std::atomic<uint64_t> map_gen{0};                 // bumped by every TLB flush or invalidation
    uint64_t live_blocks = 0;
    uint64_t last_used = 0;                           // use_clock when last selected or left (mutex)
    bool destroying = false;                          // its blocks go with it (mutex)
    std::map<uint64_t, van::FileRange> files;         // declared file mappings by start (aux_mu)
    std::map<uint64_t, van::Binding*> bindings;       // native units bound here, by page VA (mutex)
    van::NtEntry* ntab = nullptr;                     // native target table (with the first binding)
    // records {van_rgn_gadget_target_*, target} of uncovered targets of indirect
    // branches by target (mutex); freed with the space
    std::unordered_map<uint64_t, van::RgnRec*> rgn_gadget_recs;
};

struct van_cpu {
    van::VcpuAsm a{};  // first: x25 points here
    // translate_block's buffers, kept between translations (owner only)
    std::vector<uint64_t> tx_w;
    std::vector<uint16_t> tx_slot_start;
    std::vector<van::Tx::Rec> tx_recs;
    std::vector<van::Tx::Fix> tx_fixes;
    std::vector<van::Tx::GPos> tx_gpos;
    van_engine* e = nullptr;
    // the selected address space: written under the engine mutex (by the
    // owner, or by a destroy of the space on another thread while the
    // owner is outside van_run), read by the owner without it
    std::atomic<van_aspace*> as{nullptr};
    van_exit hexit{};  // filled by helpers for VAN_VC_EXIT_HELPER
    van_stats stats{};  // written by the owner only
    // Native units: the owner's copy of frame-cache results (rgn_match),
    // direct-mapped by host page, valid while the bucket's code generation
    // and the registration generation stay.
    struct RgnFrame {
        uintptr_t frame = 0;
        uint64_t code_gen = 0, rgn_gen = 0;
        const van::UnitRec* unit = nullptr;
    };
    static constexpr size_t kRgnFrames = 256;
    RgnFrame rgn_fc[kRgnFrames]{};
    van_precompiled_env pre_env{};  // TLBs and pending word for precompiled code
    std::atomic<uint64_t> blocks_invalidated{0};  // written by whoever kills blocks
    std::atomic<uint64_t> tlb_flushes{0};         // written by whoever empties a bank of it
    std::atomic<bool> running{false};  // inside van_run past its first quiescent point
    std::atomic<uint64_t> qgen{0};     // engine gen at the last quiescent point (written by the owner)
    van::Freeable freeable;  // what this vCPU frees after it drops the mutex
    // TLB banks: the read and write TLBs of the address spaces this vCPU
    // selected last (the selected one's are a.rtlb/a.wtlb); written under
    // the engine mutex, the filled indices by the owner.
    struct TlbBank {
        van::TlbEntry* r = nullptr;
        van::TlbEntry* w = nullptr;
        van_aspace* as = nullptr;  // null: holds nothing
        uint64_t used = 0;         // van_engine::use_clock when last selected
        std::vector<uint32_t> log; // filled indices since its last flush
        bool overflow = false;
        // dropped at the owner's next run or selection (set by a flush of
        // another address space while this one is selected)
        std::atomic<bool> stale{false};
    };
    static constexpr int kTlbBanks = 4;
    TlbBank banks[kTlbBanks];
    TlbBank* bank = nullptr;  // the selected address space's bank
    // Page-crossing structure accesses (van_h_addr / van_h_commit).
    alignas(16) uint8_t bounce[64]{};
    uint8_t* bounce_dst[2]{};
    uint32_t bounce_len[2]{};
    bool bounce_pending = false;
    // A link slot's value for one transition the resolver does not patch.
    alignas(16) uint64_t rgn_once[2]{};
};

namespace van {
// TLB: host address of the guest page (untagged, page aligned) for an access,
// filling the TLB from the provider; null with *fault set on failure.
uint8_t* tlb_page(van_cpu* c, uint64_t page, uint32_t access, uint32_t* fault);
void tlb_flush_all(van_cpu* c);
void tlb_flush_range(van_cpu* c, uint64_t va, uint64_t len);
// Kills one block (engine mutex held): unpublishes it, resets its links and
// its indirect-table entry, and retires it. Returns true if it was live.
// whole_space: the caller kills every block of the space and empties the
// space's block map and page index itself (kill_all).
bool kill_block(van_engine* e, Block* b, bool whole_space = false);
// Kills every block read from host pages overlapping [host, host+len) and
// bumps their code generations (mutex held).
void kill_code_host(van_engine* e, uintptr_t host, size_t len);
// Frees the retired blocks and tables no running vCPU can still refer to
// (mutex held), or moves them to *out for the caller to free after it
// drops the mutex.
void free_dead(van_engine* e, Freeable* out = nullptr);
void ring_clear(van_engine* e, VcpuAsm* a);  // the owner's rings (gadget and region), or those of one not running
// 16-byte single-copy-atomic store (FEAT_LSE2) a concurrent ldp sees whole.
inline void store_pair(void* p, uint64_t a, uint64_t b) {
    __asm__ volatile("dmb ishst\n\tstp %1, %2, [%0]" ::"r"(p), "r"(a), "r"(b) : "memory");
}
void link_reset(Link* l);
void link_patch(Link* l, Block* t);
// The next van_engine::gen for something retired, and the count of retired
// things not yet freed (mutex held).
uint64_t retire_gen_next(van_engine* e);
void ndead_update(van_engine* e);
// 16-byte single-copy-atomic load (FEAT_LSE2), the gadgets' read of a ring,
// table or link entry.
inline void load_pair(const void* p, uint64_t* a, uint64_t* b) {
    uint64_t x, y;
    __asm__ volatile("ldp %0, %1, [%2]" : "=r"(x), "=r"(y) : "r"(p) : "memory");
    *a = x;
    *b = y;
}
void itab_clear(van_engine* e, PcLink* itab);
// Drops the translations whose PC is in the untagged [va, va+len) and makes
// translations in flight transient (takes the mutex; TLBs stay).
void drop_code_range(van_aspace* as, uint64_t va, uint64_t len);
// Drops every translation that enters r's code (takes the mutex).
void drop_precompiled(van_engine* e, const PreReg* r);
}  // namespace van

inline uint32_t van::form_field(const FormDesc* f, uint32_t insn, const char* name, bool* found) {
    for (uint16_t i = 0; i < f->nfields; ++i) {
        const FieldDesc& d = kFormFields[f->field0 + i];
        const char* a = d.name;
        const char* b = name;
        while (*a && *a == *b) {
            ++a;
            ++b;
        }
        if (*a == 0 && *b == 0) {
            if (found) *found = true;
            return (insn >> d.lsb) & ((1u << d.width) - 1);
        }
    }
    if (found) *found = false;
    return 0;
}
