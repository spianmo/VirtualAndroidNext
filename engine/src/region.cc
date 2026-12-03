// SPDX-License-Identifier: GPL-2.0-or-later
//
// Native units (region ABI, engine/README.md "Native units"): the identity
// functions units are matched with, their registration, the frame cache,
// bindings and their kills, the region return ring, and the helpers region
// code calls through its trampolines (TLB fill, SP window, the indirect and
// link resolvers).
#include <algorithm>
#include <cstring>
#include <new>
#include <set>
#include <unordered_set>

#include "internal.h"

namespace {

// ---- SHA-256 (FIPS 180-4) ----------------------------------------------------------

constexpr uint32_t kSha256K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

inline uint32_t ror32(uint32_t x, unsigned r) { return (x >> r) | (x << (32 - r)); }

void sha256_block(uint32_t h[8], const uint8_t* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i)
        w[i] = uint32_t(p[4 * i]) << 24 | uint32_t(p[4 * i + 1]) << 16 | uint32_t(p[4 * i + 2]) << 8 |
               uint32_t(p[4 * i + 3]);
    for (int i = 16; i < 64; ++i) {
        const uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (int i = 0; i < 64; ++i) {
        const uint32_t s1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        const uint32_t ch = (e & f) ^ (~e & g);
        const uint32_t t1 = k + s1 + ch + kSha256K[i] + w[i];
        const uint32_t s0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        const uint32_t t2 = s0 + maj;
        k = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + t2;
    }
    h[0] += a;
    h[1] += b;
    h[2] += c;
    h[3] += d;
    h[4] += e;
    h[5] += f;
    h[6] += g;
    h[7] += k;
}

}  // namespace

namespace van {

// SHA-256 of n bytes (any length), 32 bytes out.
void sha256(const void* data, size_t n, uint8_t out[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                     0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t left = n;
    for (; left >= 64; left -= 64, p += 64) sha256_block(h, p);
    uint8_t tail[128] = {};
    std::memcpy(tail, p, left);
    tail[left] = 0x80;
    const size_t tlen = left < 56 ? 64 : 128;
    const uint64_t bits = uint64_t(n) * 8;
    for (int i = 0; i < 8; ++i) tail[tlen - 1 - i] = uint8_t(bits >> (8 * i));
    sha256_block(h, tail);
    if (tlen == 128) sha256_block(h, tail + 64);
    for (int i = 0; i < 8; ++i) {
        out[4 * i] = uint8_t(h[i] >> 24);
        out[4 * i + 1] = uint8_t(h[i] >> 16);
        out[4 * i + 2] = uint8_t(h[i] >> 8);
        out[4 * i + 3] = uint8_t(h[i]);
    }
}

// The engine-private part of a binding (engine mutex).
struct BindingPriv {
    van_aspace* as = nullptr;
    uintptr_t frame = 0;
    bool dead = false;
    uint32_t nlinks = 0, nics = 0, nexits = 0;
    uint32_t frame_idx = 0;                         // index in van_engine::rgn_frame_bindings[frame]
    size_t bytes = 0;
    std::vector<Block*> heads;                      // head blocks that enter through it
    std::unordered_map<uint32_t, RgnRec*> recs;     // entry records by word
    std::vector<Binding*> out;                      // per link and IC slot: the binding it leads into
    std::set<std::pair<Binding*, uint32_t>> in;     // the slots of bindings that lead into this one
    std::unordered_set<uint32_t> ntab_idx;          // native table entries it filled
};

namespace {

constexpr uint64_t kNoPc = VAN_RGN_NO_PC;
constexpr uint64_t kVaTop = 1ull << 56;
constexpr size_t kFrameCacheMax = size_t(1) << 16;

const void* const kTails[2][VAN_RGN_RH_COUNT] = {
    {reinterpret_cast<const void*>(&van_rgn_exit_p), reinterpret_cast<const void*>(&van_rgn_step_p),
     reinterpret_cast<const void*>(&van_rgn_poll_p), reinterpret_cast<const void*>(&van_rgn_insn_p),
     reinterpret_cast<const void*>(&van_rgn_fill), reinterpret_cast<const void*>(&van_rgn_resolve),
     reinterpret_cast<const void*>(&van_rgn_indirect_p), reinterpret_cast<const void*>(&van_rgn_link_resolve),
     reinterpret_cast<const void*>(&van_rgn_link_gadgets_p), reinterpret_cast<const void*>(&van_rgn_spw)},
    {reinterpret_cast<const void*>(&van_rgn_exit_s), reinterpret_cast<const void*>(&van_rgn_step_s),
     reinterpret_cast<const void*>(&van_rgn_poll_s), reinterpret_cast<const void*>(&van_rgn_insn_s),
     reinterpret_cast<const void*>(&van_rgn_fill), reinterpret_cast<const void*>(&van_rgn_resolve),
     reinterpret_cast<const void*>(&van_rgn_indirect_s), reinterpret_cast<const void*>(&van_rgn_link_resolve),
     reinterpret_cast<const void*>(&van_rgn_link_gadgets_s), reinterpret_cast<const void*>(&van_rgn_spw)},
};
static_assert(VAN_RGN_RH_EXIT == 0 && VAN_RGN_RH_STEP == 1 && VAN_RGN_RH_POLL == 2 && VAN_RGN_RH_INSN == 3 &&
              VAN_RGN_RH_FILL == 4 && VAN_RGN_RH_RESOLVE == 5 && VAN_RGN_RH_INDIRECT == 6 &&
              VAN_RGN_RH_LINK_RESOLVE == 7 && VAN_RGN_RH_LINK_GADGETS == 8 && VAN_RGN_RH_SPW == 9);

inline van_cpu* cpu_of(VcpuAsm* a) { return reinterpret_cast<van_cpu*>(a); }
inline uint64_t u64(const void* p) { return reinterpret_cast<uint64_t>(p); }
inline uint32_t ntab_index(uint64_t pc) {
    return uint32_t((pc ^ (pc >> VAN_RGN_NT_SHIFT)) >> 2) & (VAN_RGN_NT_ENTRIES - 1);
}
inline uint32_t word_of(uint64_t pc) { return uint32_t((pc & ~kPageMask) >> 2); }

NtEntry* ntab_alloc() {
    auto* t = static_cast<NtEntry*>(std::aligned_alloc(64, sizeof(NtEntry) * VAN_RGN_NT_ENTRIES));
    if (!t) out_of_memory("native target table");
    for (uint32_t i = 0; i < VAN_RGN_NT_ENTRIES; ++i) t[i] = {kNoPc, nullptr};
    return t;
}

// A slot back to its empty value: an unresolved link, or an empty IC.
void slot_reset(Binding* owner, uint32_t k) {
    if (k < owner->priv->nlinks) store_pair(owner->slot(k), u64(reinterpret_cast<const void*>(&van_rgn_link_resolve)), u64(owner));
    else store_pair(owner->slot(k), kNoPc, 0);
}

// Slot k of owner no longer leads into the binding it was resolved to.
void slot_unlink(Binding* owner, uint32_t k) {
    Binding* t = owner->priv->out[k];
    if (!t) return;
    t->priv->in.erase({owner, k});
    owner->priv->out[k] = nullptr;
    slot_reset(owner, k);
}

void slot_link(Binding* owner, uint32_t k, Binding* t, uint64_t a, uint64_t b) {
    owner->priv->out[k] = t;
    t->priv->in.insert({owner, k});
    store_pair(owner->slot(k), a, b);
}

// The entry record of word in b (made on first use), or null when the unit
// does not cover it.
RgnRec* rec_of(Binding* b, uint32_t word) {
    const int32_t off = b->entries[word];
    if (!off) return nullptr;
    RgnRec*& r = b->priv->recs[word];
    if (!r) {
        r = new (std::nothrow) RgnRec{static_cast<const uint8_t*>(b->code) + 4 * ptrdiff_t(off), b};
        if (!r) out_of_memory("entry record");
    }
    return r;
}

void ntab_make(van_engine* e, van_aspace* as) {
    if (!as->ntab) {
        // every vCPU that has the space selected uses it from its next
        // indirect branch on (one 8-byte store; the empty table stays valid)
        as->ntab = ntab_alloc();
        for (van_cpu* x : e->cpus)
            if (x->as.load(std::memory_order_relaxed) == as)
                __atomic_store_n(&x->a.ntab, static_cast<const void*>(as->ntab), __ATOMIC_RELEASE);
    }
}

void ntab_put(van_engine* e, van_aspace* as, uint64_t pc, RgnRec* r) {
    ntab_make(e, as);
    const uint32_t i = ntab_index(pc);
    store_pair(&as->ntab[i], pc, u64(r));
    r->binding->priv->ntab_idx.insert(i);
}

// A table entry for an uncovered target (gadget_rec): no binding tracks it.
void ntab_put_gadgets(van_engine* e, van_aspace* as, uint64_t pc, const RgnRec* r) {
    ntab_make(e, as);
    store_pair(&as->ntab[ntab_index(pc)], pc, u64(r));
}

// The record of an uncovered target of indirect branches in as: its entry
// takes the gadget path's indirect branch to the target (x27 = the target),
// so the table and IC slots send region code there without the resolver.
// Made once per target (mutex held) and kept until the space goes, so a
// vCPU that loaded it from an entry since overwritten may still use it; at
// most kGadgetRecsMax per space.
constexpr size_t kGadgetRecsMax = size_t(1) << 16;
const void* const kGadgetTarget[2] = {reinterpret_cast<const void*>(&van_rgn_gadget_target_p),
                                      reinterpret_cast<const void*>(&van_rgn_gadget_target_s)};
const RgnRec* gadget_rec(van_engine* e, van_aspace* as, uint64_t target) {
    auto it = as->rgn_gadget_recs.find(target);
    if (it != as->rgn_gadget_recs.end()) return it->second;
    const int map = e->rgn_map.load(std::memory_order_relaxed);
    if (map < 0 || as->rgn_gadget_recs.size() >= kGadgetRecsMax) return nullptr;
    auto* r = new (std::nothrow) RgnRec{kGadgetTarget[map], reinterpret_cast<Binding*>(target)};
    if (!r) out_of_memory("entry record");
    as->rgn_gadget_recs[target] = r;
    return r;
}

// Whether entry e of u starts inside its hot or its cold code.
bool entry_inside(const van_unit& u, int32_t e) {
    if (e > 0 && 4 * uint64_t(e) < u.code_size) return true;
    const uint64_t at = u64(u.code) + uint64_t(4 * int64_t(e));
    return u.cold && at >= u64(u.cold) && at - u64(u.cold) < u.cold_size;
}

bool unit_valid(const van_unit& u) {
    if (u.flags || !u.code || (u64(u.code) & 3) || u.code_size == 0 || u.code_size > VAN_RGN_MAX_CODE ||
        !u.entries)
        return false;
    if ((u64(u.cold) & 3) || u.cold_size > VAN_RGN_MAX_CODE || (u.cold_size & 3) || (u.code_size & 3) ||
        (!u.cold) != (u.cold_size == 0))
        return false;
    if (u.nlinks > VAN_RGN_MAX_SLOTS || u.nics > VAN_RGN_MAX_SLOTS || u.nexits > VAN_RGN_MAX_SLOTS) return false;
    if ((u.nlinks && !u.links) || (u.nexits && !u.exits)) return false;
    for (uint32_t i = 0; i < VAN_GUEST_PAGE_SIZE / 4; ++i)
        if (u.entries[i] && !entry_inside(u, u.entries[i])) return false;
    for (uint32_t i = 0; i < u.nexits; ++i)
        if ((u.exits[i].target & 3) || u.exits[i].mode > VAN_UNIT_EXIT_BLOCK) return false;
    for (uint32_t i = 0; i < u.nlinks; ++i) {
        const van_unit_link& l = u.links[i];
        if ((l.target & 3) || l.exit >= u.nexits) return false;
        if (u.exits[l.exit].mode != VAN_UNIT_EXIT_BLOCK || u.exits[l.exit].target != l.target) return false;
    }
    return true;
}

// The target binding and record for an executable page of as at target, or
// null; looked up without the mutex (the provider, the frame cache). Fills
// *frame, *u, *gens for the check under the mutex.
struct Lookup {
    uintptr_t frame = 0;
    const UnitRec* u = nullptr;
    uint64_t map_gen = 0, code_gen = 0, rgn_gen = 0;
    bool mapped = false;
};
Lookup lookup_target(van_cpu* c, van_aspace* as, uint64_t target) {
    van_engine* e = c->e;
    Lookup r;
    r.map_gen = as->map_gen.load(std::memory_order_acquire);
    van_page pg{};
    if (as->ops.translate(as->ctx, target & kPageMask, VAN_ACCESS_EXEC, &pg) != 0 || !pg.host ||
        !(pg.prot & VAN_PROT_EXEC))
        return r;
    r.mapped = true;
    r.frame = reinterpret_cast<uintptr_t>(pg.host);
    r.code_gen = e->code_gen[code_bucket(r.frame)].load(std::memory_order_acquire);
    r.u = rgn_match(e, c, pg.host, r.code_gen, &r.rgn_gen);
    VAN_TEST_POINT(kRgnLookedUp, c, target);
    return r;
}
bool lookup_current(van_engine* e, van_aspace* as, const Lookup& l) {
    return as->map_gen.load(std::memory_order_relaxed) == l.map_gen &&
           e->code_gen[code_bucket(l.frame)].load(std::memory_order_relaxed) == l.code_gen &&
           e->rgn_gen.load(std::memory_order_relaxed) == l.rgn_gen;
}

}  // namespace

const UnitRec* rgn_match(van_engine* e, van_cpu* c, const void* host, uint64_t code_gen, uint64_t* gen) {
    *gen = e->rgn_gen.load(std::memory_order_acquire);
    if (e->rgn_live.load(std::memory_order_acquire) == 0) return nullptr;
    const uintptr_t frame = reinterpret_cast<uintptr_t>(host);
    van_cpu::RgnFrame* own = c ? &c->rgn_fc[(frame >> VAN_GUEST_PAGE_SHIFT) & (van_cpu::kRgnFrames - 1)] : nullptr;
    if (own && own->frame == frame && own->code_gen == code_gen && own->rgn_gen == *gen) return own->unit;
    {
        // An entry stays until its frame's code is killed or the registrations
        // change, so a bucket's newer generation alone does not make the page
        // be read again. kill_code_host() raises the generation and erases the
        // frame's entry in one hold of aux_mu: a caller that read the raised
        // generation (code_gen, before this lock) finds no entry made from the
        // old bytes; one that read the old generation may get it, but the
        // generation it checks its result against has changed.
        std::lock_guard<std::mutex> lock(e->aux_mu);
        auto it = e->rgn_frames.find(frame);
        if (it != e->rgn_frames.end() && it->second.rgn_gen == *gen) {
            if (own) *own = {frame, code_gen, *gen, it->second.unit};
            return it->second.unit;
        }
    }
    // The page's bytes, each word read once (another thread may rewrite it;
    // the code generation says whether the result may be cached).
    alignas(16) uint32_t words[VAN_GUEST_PAGE_SIZE / 4];
    const auto* src = static_cast<const uint32_t*>(host);
    for (uint32_t i = 0; i < VAN_GUEST_PAGE_SIZE / 4; ++i) words[i] = __atomic_load_n(&src[i], __ATOMIC_RELAXED);
    const uint64_t index = code_hash(words, VAN_GUEST_PAGE_SIZE / 4);
    bool candidates;
    {
        std::lock_guard<std::mutex> lock(e->aux_mu);
        candidates = e->rgn_index.count(index) != 0;
    }
    const UnitRec* found = nullptr;
    uint8_t digest[32];
    if (candidates) sha256(words, VAN_GUEST_PAGE_SIZE, digest);
    std::lock_guard<std::mutex> lock(e->aux_mu);
    if (candidates) {
        auto [it, end] = e->rgn_index.equal_range(index);
        for (; it != end; ++it)
            if (it->second->live && std::memcmp(it->second->u.digest, digest, 16) == 0) {
                found = it->second;
                break;
            }
    }
    if (e->code_gen[code_bucket(frame)].load(std::memory_order_acquire) == code_gen &&
        e->rgn_gen.load(std::memory_order_acquire) == *gen) {
        if (e->rgn_frames.size() >= kFrameCacheMax) e->rgn_frames.clear();
        e->rgn_frames[frame] = {code_gen, *gen, found};
        if (own) *own = {frame, code_gen, *gen, found};
    }
    if (found && c) c->stats.rgn_frames_matched++;
    return found;
}

Binding* rgn_bind(van_engine* e, van_cpu* c, van_aspace* as, uint64_t page_va, uintptr_t frame, const UnitRec* u) {
    auto it = as->bindings.find(page_va);
    if (it != as->bindings.end()) {
        Binding* b = it->second;
        if (b->priv->frame == frame && b->unit == u) return b;
        rgn_kill(e, b);  // another frame or unit at this page: out of date
    }
    const van_unit& d = u->u;
    const uint32_t nslots = d.nlinks + d.nics;
    const size_t bytes =
        (size_t(VAN_RGN_BND_SLOTS) + 16 * size_t(nslots) + size_t(VAN_LK_SIZE) * d.nexits + 63) & ~size_t(63);
    void* mem = std::aligned_alloc(VAN_RGN_BND_ALIGN, bytes);
    if (!mem) out_of_memory("binding");
    std::memset(mem, 0, bytes);
    auto* b = new (mem) Binding;
    auto* p = new (std::nothrow) BindingPriv;
    if (!p) out_of_memory("binding");
    b->va = page_va;
    b->code = d.code;
    b->entries = d.entries;
    b->unit = u;
    b->priv = p;
    p->as = as;
    p->frame = frame;
    p->nlinks = d.nlinks;
    p->nics = d.nics;
    p->nexits = d.nexits;
    p->bytes = bytes;
    p->out.assign(nslots, nullptr);
    for (uint32_t k = 0; k < nslots; ++k) slot_reset(b, k);
    for (uint32_t i = 0; i < d.nexits; ++i) {
        Link* l = b->exit(nslots, i);
        const bool step = d.exits[i].mode == VAN_UNIT_EXIT_STEP;
        l->gadget = kGadgetAddr[step ? G_unresolved_x : G_unresolved];
        l->op = reinterpret_cast<const uint64_t*>(&l->self);
        l->target_pc = page_va + uint64_t(int64_t(d.exits[i].target));
        l->self = l;
        l->bmode = u64(b) | (step ? kModeExit : 0);
    }
    as->bindings[page_va] = b;
    auto& fv = e->rgn_frame_bindings[frame];
    p->frame_idx = uint32_t(fv.size());
    fv.push_back(b);
    e->live_bytes += bytes;
    if (c) c->stats.rgn_bindings++;
    return b;
}

void rgn_attach(Binding* bd, Block* b) {
    b->rgn = bd;
    b->rgn_idx = uint32_t(bd->priv->heads.size());
    bd->priv->heads.push_back(b);
    b->stream[b->rgn_word] = u64(bd);
}

void rgn_detach(Block* b) {
    Binding* bd = b->rgn;
    if (!bd) return;
    auto& v = bd->priv->heads;
    const uint32_t i = b->rgn_idx;
    if (i < v.size() && v[i] == b) {
        v[i] = v.back();
        v[i]->rgn_idx = i;
        v.pop_back();
    }
}

void rgn_kill(van_engine* e, Binding* b) {
    BindingPriv* p = b->priv;
    if (p->dead) return;
    p->dead = true;
    van_aspace* as = p->as;
    auto it = as->bindings.find(b->va);
    if (it != as->bindings.end() && it->second == b) as->bindings.erase(it);
    auto ft = e->rgn_frame_bindings.find(p->frame);
    if (ft != e->rgn_frame_bindings.end()) {
        auto& v = ft->second;
        const uint32_t i = p->frame_idx;
        if (i < v.size() && v[i] == b) {
            v[i] = v.back();
            v[i]->priv->frame_idx = i;
            v.pop_back();
        }
        if (v.empty()) e->rgn_frame_bindings.erase(ft);
    }
    const uint32_t nslots = p->nlinks + p->nics;
    for (uint32_t i = 0; i < p->nexits; ++i) link_reset(b->exit(nslots, i));
    for (uint32_t k = 0; k < nslots; ++k) slot_unlink(b, k);
    while (!p->in.empty()) {
        const auto [owner, k] = *p->in.begin();
        slot_unlink(owner, k);
    }
    if (as->ntab)
        for (uint32_t i : p->ntab_idx)
            if (as->ntab[i].rec && as->ntab[i].rec->binding == b) store_pair(&as->ntab[i], kNoPc, 0);
    p->ntab_idx.clear();
    const std::vector<Block*> heads = p->heads;
    for (Block* h : heads) kill_block(e, h);
    p->heads.clear();
    e->live_bytes -= p->bytes;
    b->retire_gen = retire_gen_next(e);
    e->rgn_dead.push_back(b);
    ndead_update(e);
    // vCPUs of the space may hold ring entries into it or run its code:
    // they leave region code at their next poll and clear their rings.
    for (van_cpu* c : e->cpus)
        if (c->as.load(std::memory_order_relaxed) == as)
            __atomic_fetch_or(&c->a.pending, uint32_t(VAN_RGN_PENDING_KILL), __ATOMIC_SEQ_CST);
}

void rgn_kill_range(van_engine* e, van_aspace* as, uint64_t lo, uint64_t hi) {
    std::vector<Binding*> v;
    for (auto it = as->bindings.lower_bound(lo); it != as->bindings.end() && it->first < hi; ++it)
        v.push_back(it->second);
    for (Binding* b : v) rgn_kill(e, b);
}

void rgn_forget_frames(van_engine* e, uintptr_t first, uintptr_t last) {
    const uintptr_t n = ((last - first) >> VAN_GUEST_PAGE_SHIFT) + 1;
    if (n <= e->rgn_frames.size()) {
        for (uintptr_t f = first;; f += VAN_GUEST_PAGE_SIZE) {
            e->rgn_frames.erase(f);
            if (f == last) break;
        }
    } else {
        for (auto it = e->rgn_frames.begin(); it != e->rgn_frames.end();)
            it = it->first >= first && it->first <= last ? e->rgn_frames.erase(it) : std::next(it);
    }
}

void rgn_kill_frames(van_engine* e, uintptr_t first, uintptr_t last) {
    if (e->rgn_frame_bindings.empty()) return;
    std::vector<Binding*> v;
    const uintptr_t npages = ((last - first) >> VAN_GUEST_PAGE_SHIFT) + 1;
    if (npages <= e->rgn_frame_bindings.size()) {
        for (uintptr_t f = first;; f += VAN_GUEST_PAGE_SIZE) {
            auto it = e->rgn_frame_bindings.find(f);
            if (it != e->rgn_frame_bindings.end()) v.insert(v.end(), it->second.begin(), it->second.end());
            if (f == last) break;
        }
    } else {
        for (auto& [f, bs] : e->rgn_frame_bindings)
            if (f >= first && f <= last) v.insert(v.end(), bs.begin(), bs.end());
    }
    for (Binding* b : v) rgn_kill(e, b);
}

void rgn_table_enter(van_cpu* c, Block* b, uint64_t pc) {
    Binding* bd = b->rgn;
    if (!bd || bd->priv->dead) return;
    if (RgnRec* r = rec_of(bd, word_of(pc))) ntab_put(c->e, bd->priv->as, pc, r);
}

void rgn_ring_clear(van_engine* e, VcpuAsm* a) {
    // Only its owner reads the ring: plain stores. Nothing writes it before
    // the first registration, so an initialized ring stays empty until then.
    if (a->rr_top && e->rgn_map.load(std::memory_order_relaxed) < 0) return;
    for (RgnRingEntry& r : a->rr) {
        r.pc = kNoPc;
        r.host = reinterpret_cast<const void*>(&van_rgn_ring_empty);
        r.binding = &e->rgn_dummy;
    }
    a->rr_top = &a->rr[0];
}

// The owner reads the window, and only inside van_run, where nobody else
// drops it: a plain 16-byte store.
void rgn_spw_drop(VcpuAsm* a) {
    __asm__ volatile("stp %1, %2, [%0]" ::"r"(&a->spw_va), "r"(kInvalidTag), "r"(uint64_t(0)) : "memory");
}

void rgn_fill_tails(van_engine* e, VcpuAsm* a) {
    const int map = e->rgn_map.load(std::memory_order_acquire);
    if (map < 0) return;
    for (uint32_t k = 0; k < VAN_RGN_RH_COUNT; ++k) a->rh[k] = kTails[map][k];
}

void rgn_init(van_engine* e) {
    e->rgn_empty_ntab = ntab_alloc();
    e->rgn_dummy.va = kNoPc;
}

void rgn_destroy(van_engine* e) {
    std::free(e->rgn_empty_ntab);
    e->rgn_empty_ntab = nullptr;
}

bool rgn_binding_dead(const Binding* b) { return b->priv->dead; }

void free_binding(Binding* b) {
    for (auto& [w, r] : b->priv->recs) delete r;
    delete b->priv;
    std::free(b);
}

}  // namespace van

using namespace van;

// ---- helpers called by the trampolines (AAPCS64, on the vCPU's thread) --------------

extern "C" {

// RH_FILL: fills the TLB for an access of the descriptor's size at the
// untagged va; 0 when the TLB holds its page now, 1 when it cannot (a
// fault, a page crossing): region code then leaves for gadget code there.
uint64_t van_rgn_fill_c(VcpuAsm* a, uint64_t va, uint64_t desc) {
    van_cpu* c = cpu_of(a);
    c->stats.rgn_fills++;
    const uint64_t size = (desc & 0xff) + 1;
    if (va >= kVaTop || (va & ~kPageMask) + size > VAN_GUEST_PAGE_SIZE) return 1;
    const uint64_t page = va & kPageMask;
    const bool rw = desc & VAN_RGN_FILL_RW;
    const bool write = rw || (desc & VAN_RGN_FILL_WRITE);
    const bool read = rw || !write;
    uint32_t fault = 0;
    if (read && !tlb_page(c, page, VAN_ACCESS_READ, &fault)) return 1;
    if (write && !tlb_page(c, page, VAN_ACCESS_WRITE, &fault)) return 1;
    return 0;
}

// RH_SPW: the SP window covers the page of an SP-based access when the read
// and the write TLB hold it with one addend; 0 when it does now. A read
// does not ask the provider for write access.
uint64_t van_rgn_spw_c(VcpuAsm* a, uint64_t va, uint64_t desc) {
    van_cpu* c = cpu_of(a);
    c->stats.rgn_fills++;
    const uint64_t size = (desc & 0xff) + 1;
    if (va >= kVaTop || (va & ~kPageMask) + size > VAN_GUEST_PAGE_SIZE) return 1;
    const uint64_t page = va & kPageMask;
    const bool write = desc & (VAN_RGN_FILL_WRITE | VAN_RGN_FILL_RW);
    uint32_t fault = 0;
    if (!tlb_page(c, page, VAN_ACCESS_READ, &fault)) return 1;
    if (write && !tlb_page(c, page, VAN_ACCESS_WRITE, &fault)) return 1;
    const uint32_t i = uint32_t(page >> VAN_GUEST_PAGE_SHIFT) & (VAN_TLB_ENTRIES - 1);
    if (a->rtlb[i].tag != page || a->wtlb[i].tag != page || a->rtlb[i].addend != a->wtlb[i].addend) return 1;
    store_pair(&a->spw_va, page, a->rtlb[i].addend);
    return 0;
}

// RH_RESOLVE: the entry record for an indirect branch to target (BranchAddr),
// or null (the gadget path then takes it). Fills the IC slot icslot of the
// current binding cur once in its life, and the native table. Only tries the
// engine mutex.
const RgnRec* van_rgn_resolve_c(VcpuAsm* a, uint64_t target, uint64_t icslot, Binding* cur) {
    van_cpu* c = cpu_of(a);
    van_engine* e = c->e;
    c->stats.rgn_resolves++;
    van_aspace* as = c->as.load(std::memory_order_relaxed);
    if (!as || (target & 3) || target >= kVaTop) return nullptr;
    const Lookup l = lookup_target(c, as, target);
    const bool covered = l.u && l.u->u.entries[word_of(target)];
    if (!covered && !l.mapped) return nullptr;  // the gadget path faults
    EngineLock lk(e->mu, std::try_to_lock);
    if (!lk.owns_lock() || !lookup_current(e, as, l)) return nullptr;
    if (!covered) {
        // An executable target no unit covers: the site's IC and the table
        // lead to the gadget path from now on (a record that is never wrong,
        // only slower should the page get a unit later).
        const RgnRec* g = gadget_rec(e, as, target);
        if (!g) return nullptr;
        if (icslot && cur && cur != &e->rgn_dummy && !cur->priv->dead) {
            const uint64_t base = u64(cur) + VAN_RGN_BND_SLOTS;
            const uint64_t k = (icslot - base) / 16;
            BindingPriv* p = cur->priv;
            if (icslot >= base && (icslot - base) % 16 == 0 && k >= p->nlinks && k < uint64_t(p->nlinks) + p->nics &&
                !p->out[k] && cur->slot(uint32_t(k))[0] == kNoPc)
                store_pair(cur->slot(uint32_t(k)), target, u64(g));
        }
        ntab_put_gadgets(e, as, target, g);
        return g;
    }
    Binding* t = rgn_bind(e, c, as, target & kPageMask, l.frame, l.u);
    RgnRec* r = rec_of(t, word_of(target));
    if (icslot && cur && cur != &e->rgn_dummy && !cur->priv->dead) {
        const uint64_t base = u64(cur) + VAN_RGN_BND_SLOTS;
        const uint64_t k = (icslot - base) / 16;
        BindingPriv* p = cur->priv;
        if (icslot >= base && (icslot - base) % 16 == 0 && k >= p->nlinks && k < uint64_t(p->nlinks) + p->nics &&
            !p->out[k] && cur->slot(uint32_t(k))[0] == kNoPc)
            slot_link(cur, uint32_t(k), t, target, u64(r));
    }
    ntab_put(e, as, target, r);
    return r;
}

// RH_LINK_RESOLVE: link slot `slot` of owner reached unresolved. Returns the
// pair region code loads {code, x27} and branches through: the slot once it
// is patched to the target's native entry (or to gadget code when the target
// page has no entry for it), or a one-time pair when the slot stays as it is
// (the target is not mapped, or its mapping or code changed meanwhile).
const uint64_t* van_rgn_link_resolve_c(VcpuAsm* a, Binding* owner, uint64_t* slot) {
    van_cpu* c = cpu_of(a);
    van_engine* e = c->e;
    c->stats.rgn_resolves++;
    van_aspace* as = c->as.load(std::memory_order_relaxed);
    const van_unit& d = owner->unit->u;
    const uint32_t k = uint32_t((u64(slot) - u64(owner) - VAN_RGN_BND_SLOTS) / 16);
    const van_unit_link& ln = d.links[k];
    Link* ex = owner->exit(d.nlinks + d.nics, ln.exit);
    const uint64_t target = owner->va + uint64_t(int64_t(ln.target));
    const uint64_t gadgets = u64(a->rh[VAN_RGN_RH_LINK_GADGETS]);
    auto once = [&](uint64_t x, uint64_t y) -> const uint64_t* {
        c->rgn_once[0] = x;
        c->rgn_once[1] = y;
        return c->rgn_once;
    };
    if (!as || (target & 3) || target >= kVaTop) return once(gadgets, u64(ex));
    const Lookup l = lookup_target(c, as, target);
    if (!l.mapped) return once(gadgets, u64(ex));
    EngineLock lk(e->mu);
    BindingPriv* p = owner->priv;
    if (p->dead || !lookup_current(e, as, l)) return once(gadgets, u64(ex));
    if (p->out[k]) return slot;  // resolved by another vCPU meanwhile
    uint64_t x, y;
    load_pair(slot, &x, &y);
    if (x == gadgets) return slot;
    if (!l.u || !l.u->u.entries[word_of(target)]) {
        store_pair(slot, gadgets, u64(ex));  // gadget code while the target's frame stays
        return slot;
    }
    Binding* t = rgn_bind(e, c, as, target & kPageMask, l.frame, l.u);
    if (p->dead) return once(gadgets, u64(ex));  // rgn_bind replaced the owner itself
    RgnRec* r = rec_of(t, word_of(target));
    slot_link(owner, k, t, u64(r->entry), u64(t));
    return slot;
}

int van_engine_register_units(van_engine* e, const van_unit* units, size_t n, uint64_t* handle) {
    if (handle) *handle = 0;
    if (!e || !units || n == 0 || !handle) return VAN_UNIT_E_INVALID;
    const uint64_t profile = van_unit_profile_hash();
    const uint32_t map = units[0].map;
    for (size_t i = 0; i < n; ++i) {
        const van_unit& u = units[i];
        if (u.abi != VAN_UNIT_ABI_VERSION || u.map != map || u.map > VAN_UNIT_MAP_STATE ||
            u.map_hash != van_unit_map_hash(u.map) || u.profile_hash != profile)
            return VAN_UNIT_E_ABI;
        if (!unit_valid(u)) return VAN_UNIT_E_INVALID;
    }
    auto reg = std::unique_ptr<UnitReg>(new (std::nothrow) UnitReg);
    if (!reg) return VAN_UNIT_E_INVALID;
    for (size_t i = 0; i < n; ++i) {
        auto r = std::unique_ptr<UnitRec>(new (std::nothrow) UnitRec);
        if (!r) return VAN_UNIT_E_INVALID;
        r->u = units[i];
        reg->units.push_back(std::move(r));
    }
    std::lock_guard<EngineMutex> lock(e->mu);
    std::lock_guard<std::mutex> aux(e->aux_mu);
    const int fixed = e->rgn_map.load(std::memory_order_relaxed);
    if (fixed >= 0 && uint32_t(fixed) != map) return VAN_UNIT_E_ABI;
    if (fixed < 0) {
        e->rgn_map.store(int(map), std::memory_order_release);
        for (van_cpu* c : e->cpus) rgn_fill_tails(e, &c->a);
    }
    reg->handle = e->next_unit_handle++;
    for (auto& r : reg->units) {
        r->handle = reg->handle;
        e->rgn_index.insert({r->u.index, r.get()});
    }
    *handle = reg->handle;
    e->rgn_live.fetch_add(n, std::memory_order_release);
    e->rgn_gen.fetch_add(1, std::memory_order_release);
    e->rgn_regs.push_back(std::move(reg));
    return 0;
}

void van_engine_unregister_units(van_engine* e, uint64_t handle) {
    if (!e || handle == 0) return;
    std::unordered_set<const UnitRec*> gone;
    {
        std::lock_guard<std::mutex> aux(e->aux_mu);
        UnitReg* reg = nullptr;
        for (auto& r : e->rgn_regs)
            if (r->handle == handle && r->live) reg = r.get();
        if (!reg) return;
        reg->live = false;
        for (auto& r : reg->units) {
            r->live = false;
            gone.insert(r.get());
            auto [it, end] = e->rgn_index.equal_range(r->u.index);
            for (; it != end; ++it)
                if (it->second == r.get()) {
                    e->rgn_index.erase(it);
                    break;
                }
        }
        e->rgn_live.fetch_sub(reg->units.size(), std::memory_order_release);
        // translations that looked a unit up before this point and are
        // published after it are made again (acquire checks it)
        e->rgn_gen.fetch_add(1, std::memory_order_release);
    }
    std::lock_guard<EngineMutex> lock(e->mu);
    std::vector<Binding*> victims;
    for (van_aspace* as : e->spaces)
        for (auto& [va, b] : as->bindings)
            if (gone.count(b->unit)) victims.push_back(b);
    for (Binding* b : victims) rgn_kill(e, b);
    free_dead(e);
}

uint64_t van_unit_map_hash(uint32_t map) {
    switch (map) {
    case VAN_UNIT_MAP_PINNED:
        return VAN_RGN_MAP_HASH_PINNED;
    case VAN_UNIT_MAP_STATE:
        return VAN_RGN_MAP_HASH_STATE;
    default:
        return 0;
    }
}

uint64_t van_unit_profile_hash(void) {
    // ABI version, HWCAP, HWCAP2, CTR, DCZID (as 32-bit halves), the FPCR and
    // FPSR masks, then every MRS of the ID space (CRm 0-7, op2 0-7): the
    // value's halves, or 0xffffffff twice where the read is undefined.
    uint32_t w[1 + 8 + 2 + 2 * 64];
    size_t n = 0;
    const auto put64 = [&](uint64_t v) {
        w[n++] = uint32_t(v);
        w[n++] = uint32_t(v >> 32);
    };
    w[n++] = VAN_UNIT_ABI_VERSION;
    put64(VAN_PROFILE_HWCAP);
    put64(VAN_PROFILE_HWCAP2);
    put64(VAN_PROFILE_CTR_EL0);
    put64(VAN_PROFILE_DCZID_EL0);
    w[n++] = VAN_PROFILE_FPCR_WRITABLE;
    w[n++] = VAN_PROFILE_FPSR_WRITABLE;
    for (uint32_t crm = 0; crm < 8; ++crm)
        for (uint32_t op2 = 0; op2 < 8; ++op2) {
            uint64_t v = 0;
            if (van_profile_id_reg(crm, op2, &v)) put64(v);
            else put64(~0ull);
        }
    return van_code_hash(w, n);
}

void van_unit_digest(const void* page, uint8_t out[16]) {
    uint8_t full[32];
    van::sha256(page, VAN_GUEST_PAGE_SIZE, full);
    std::memcpy(out, full, 16);
}

}  // extern "C"
