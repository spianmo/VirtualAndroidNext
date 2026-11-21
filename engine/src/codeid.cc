// SPDX-License-Identifier: GPL-2.0-or-later
//
// Code identity: the content hash of guest code, the file mappings that
// address spaces declare, the block profile and precompiled-code
// registrations, and the block head that ties them to a translation.
#include <algorithm>
#include <cstring>
#include <iterator>
#include <new>

#include "internal.h"

namespace van {

namespace {

inline uint64_t rotl(uint64_t x, unsigned r) { return (x << r) | (x >> (64 - r)); }

inline uint64_t fmix64(uint64_t h) {
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

// Index key of a profile entry (internal; the file format carries the parts).
inline uint64_t prof_key(uint64_t hash, uint64_t file_id, uint64_t file_off) {
    return fmix64(hash ^ rotl(file_id * 0x9e3779b97f4a7c15ull, 17) ^ (file_off * 0x87c37b91114253d5ull));
}

// File identity of the untagged pc in as (aux_mu held).
void file_of(const van_aspace* as, uint64_t pc, uint64_t* id, uint64_t* off) {
    *id = 0;
    *off = 0;
    if (as->files.empty()) return;
    const uint64_t upc = pc & kTagMask;
    auto it = as->files.upper_bound(upc);
    if (it == as->files.begin()) return;
    --it;
    if (upc >= it->second.end) return;
    *id = it->second.id;
    *off = it->second.off + (upc - it->first);
}

ProfEntry* prof_entry(van_engine* e, const van_aspace* as, uint64_t pc, uint64_t hash,
                      const uint32_t* words, uint32_t n) {
    uint64_t fid, foff;
    file_of(as, pc, &fid, &foff);
    std::vector<uint32_t>& slot = e->prof_index[prof_key(hash, fid, foff)];
    for (uint32_t i : slot) {
        ProfEntry& p = e->prof[i];
        if (p.hash == hash && p.file_id == fid && p.file_off == foff && p.nwords == n &&
            std::memcmp(p.words.get(), words, size_t(n) * 4) == 0)
            return &p;
    }
    ProfEntry& p = e->prof.emplace_back();
    p.hash = hash;
    p.file_id = fid;
    p.file_off = foff;
    p.nwords = n;
    p.words.reset(new (std::nothrow) uint32_t[n]);
    if (!p.words) out_of_memory("profile entry");
    std::memcpy(p.words.get(), words, size_t(n) * 4);
    slot.push_back(uint32_t(e->prof.size() - 1));
    return &p;
}

// Removes [lo, hi) from a file map, splitting ranges that straddle it.
void erase_files(std::map<uint64_t, FileRange>& m, uint64_t lo, uint64_t hi) {
    auto it = m.lower_bound(lo);
    if (it != m.begin()) {
        auto p = std::prev(it);
        const uint64_t pend = p->second.end;
        if (pend > lo) {
            p->second.end = lo;
            if (pend > hi) m[hi] = {pend, p->second.id, p->second.off + (hi - p->first)};
        }
    }
    it = m.lower_bound(lo);
    while (it != m.end() && it->first < hi) {
        if (it->second.end > hi) {
            const FileRange r = it->second;
            const uint64_t start = it->first;
            m.erase(it);
            m[hi] = {r.end, r.id, r.off + (hi - start)};
            break;
        }
        it = m.erase(it);
    }
}

// Untagged, page-aligned [lo, hi) of a declaration; false when malformed.
bool file_range(uint64_t va, uint64_t len, uint64_t* lo, uint64_t* hi) {
    const uint64_t ua = va & kTagMask;
    if ((ua & ~kPageMask) || len == 0) return false;
    const uint64_t top = 1ull << 56;
    if (len > top - ua) return false;
    const uint64_t size = (len + VAN_GUEST_PAGE_SIZE - 1) & kPageMask;
    if (size == 0 || size > top - ua) return false;
    *lo = ua;
    *hi = ua + size;
    return true;
}

}  // namespace

uint64_t code_hash(const uint32_t* words, size_t n) {
    uint64_t h = 0x56414e434f444531ull ^ (uint64_t(n) * 0x9e3779b97f4a7c15ull);
    for (size_t i = 0; i < n; ++i) {
        uint64_t k = uint64_t(words[i]) * 0x87c37b91114253d5ull;
        k = rotl(k, 31) * 0x4cf5ad432745937full;
        h ^= k;
        h = rotl(h, 27) * 5 + 0x52dce729;
    }
    h ^= uint64_t(n);
    return fmix64(h);
}

void block_head(van_engine* e, const van_aspace* as, uint64_t pc, const uint32_t* words, uint32_t n,
                BlockHead* out) {
    *out = {};
    const bool want_pre = e->pre_live.load(std::memory_order_acquire) != 0;
    if (!e->profile && !want_pre) return;
    const uint64_t hash = code_hash(words, n);
    std::lock_guard<std::mutex> lock(e->aux_mu);
    if (e->profile) out->prof = prof_entry(e, as, pc, hash, words, n);
    if (!want_pre) return;
    out->pre_gen = e->pre_gen.load(std::memory_order_relaxed);
    auto it = e->pre_index.find(hash);
    if (it == e->pre_index.end()) return;
    for (const auto& [r, i] : it->second) {
        if (!r->live || r->words.size() - i != n) continue;
        if (std::memcmp(&r->words[i], words, size_t(n) * 4) != 0) continue;
        out->pre = r;
        out->fn = r->entries[i];
        out->ctx = r->ctx;
        return;
    }
}

}  // namespace van

using namespace van;

extern "C" {

uint64_t van_code_hash(const uint32_t* words, size_t nwords) { return code_hash(words, nwords); }

int van_aspace_map_file(van_aspace* as, uint64_t va, uint64_t len, uint64_t file_id,
                        uint64_t file_offset) {
    uint64_t lo, hi;
    if (!as || file_id == 0 || !file_range(va, len, &lo, &hi)) return -1;
    {
        std::lock_guard<std::mutex> lock(as->e->aux_mu);
        erase_files(as->files, lo, hi);
        as->files[lo] = {hi, file_id, file_offset};
    }
    drop_code_range(as, lo, hi - lo);
    return 0;
}

void van_aspace_unmap_file(van_aspace* as, uint64_t va, uint64_t len) {
    if (!as || len == 0) return;
    // Any range, cut at the top of the address space like invalidations.
    const uint64_t top = 1ull << 56;
    const uint64_t ua = va & kTagMask;
    const uint64_t lo = ua & kPageMask;
    const uint64_t hi = len >= top - ua ? top : (ua + len + VAN_GUEST_PAGE_SIZE - 1) & kPageMask;
    {
        std::lock_guard<std::mutex> lock(as->e->aux_mu);
        if (as->files.empty()) return;
        erase_files(as->files, lo, hi);
    }
    drop_code_range(as, lo, hi - lo);
}

size_t van_engine_profile_size(van_engine* e) {
    if (!e) return 0;
    std::lock_guard<std::mutex> lock(e->aux_mu);
    return e->prof.size();
}

size_t van_engine_profile_read(van_engine* e, size_t first, van_profile_entry* out, size_t max) {
    if (!e || !out) return 0;
    std::lock_guard<std::mutex> lock(e->aux_mu);
    size_t n = 0;
    for (size_t i = first; i < e->prof.size() && n < max; ++i, ++n) {
        const ProfEntry& p = e->prof[i];
        van_profile_entry& o = out[n];
        o = {};
        o.hash = p.hash;
        o.file_id = p.file_id;
        o.file_offset = p.file_off;
        o.count = __atomic_load_n(&p.count, __ATOMIC_RELAXED);
        o.words = p.words.get();
        o.nwords = p.nwords;
    }
    return n;
}

void van_engine_profile_reset(van_engine* e) {
    if (!e) return;
    std::lock_guard<std::mutex> lock(e->aux_mu);
    for (ProfEntry& p : e->prof) __atomic_store_n(&p.count, uint64_t(0), __ATOMIC_RELAXED);
}

uint64_t van_engine_register_precompiled(van_engine* e, const van_precompiled_block* blk) {
    if (!e || !blk || !blk->words || !blk->entries || blk->nwords == 0 || blk->nwords > 1024 ||
        blk->flags != 0)
        return 0;
    const uint32_t n = blk->nwords;
    if (code_hash(blk->words, n) != blk->hash) return 0;
    auto r = std::unique_ptr<PreReg>(new (std::nothrow) PreReg);
    if (!r) return 0;
    r->words.assign(blk->words, blk->words + n);
    r->entries.assign(blk->entries, blk->entries + n);
    r->ctx = blk->ctx;
    std::vector<std::pair<uint64_t, uint32_t>> keys;  // suffix hash, entry index
    for (uint32_t i = 0; i < n; ++i)
        if (r->entries[i]) keys.push_back({code_hash(&r->words[i], n - i), i});
    if (keys.empty()) return 0;
    std::lock_guard<std::mutex> lock(e->aux_mu);
    r->handle = e->next_pre_handle++;
    for (const auto& [h, i] : keys) e->pre_index[h].push_back({r.get(), i});
    const uint64_t handle = r->handle;
    e->pre_regs.push_back(std::move(r));
    e->pre_live.fetch_add(1, std::memory_order_release);
    return handle;
}

void van_engine_unregister_precompiled(van_engine* e, uint64_t handle) {
    if (!e || handle == 0) return;
    PreReg* r = nullptr;
    {
        std::lock_guard<std::mutex> lock(e->aux_mu);
        for (auto& p : e->pre_regs)
            if (p->handle == handle && p->live) r = p.get();
        if (!r) return;
        r->live = false;
        for (uint32_t i = 0; i < r->words.size(); ++i) {
            if (!r->entries[i]) continue;
            auto it = e->pre_index.find(code_hash(&r->words[i], r->words.size() - i));
            if (it == e->pre_index.end()) continue;
            auto& v = it->second;
            v.erase(std::remove_if(v.begin(), v.end(), [&](const auto& x) { return x.first == r; }), v.end());
            if (v.empty()) e->pre_index.erase(it);
        }
        // Translations that looked the registration up before this point
        // and are published after it are not cached (acquire checks it).
        e->pre_gen.fetch_add(1, std::memory_order_release);
        e->pre_live.fetch_sub(1, std::memory_order_release);
    }
    drop_precompiled(e, r);
}

}  // extern "C"
