// SPDX-License-Identifier: GPL-2.0-or-later
//
// Guest address space of van-user (see guest_mem.h).
#include "guest_mem.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>

#include "hotset.h"

namespace vu {

namespace {

// Page table entry: host page address | guest prot (bits 2:0) | flags.
constexpr uint64_t kEntProt = 0x7;
constexpr uint64_t kEntPresent = 0x8;
constexpr uint64_t kEntHostProt = 0x10;  // shared file page: host prot follows the guest's

#ifndef PROT_BTI
#define PROT_BTI 0x10
#endif
#ifndef PROT_MTE
#define PROT_MTE 0x20
#endif
#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#ifndef MAP_SHARED_VALIDATE
#define MAP_SHARED_VALIDATE 0x03
#endif
#ifndef MREMAP_DONTUNMAP
#define MREMAP_DONTUNMAP 4
#endif

int host_prot_for(int prot) {
    // Shared file pages: the host mapping must not grant more than the file allows.
    return (prot & PROT_WRITE) ? PROT_READ | PROT_WRITE : PROT_READ;
}

struct Run {
    uint8_t* host;
    size_t len;
};

}  // namespace

GuestMemory::GuestMemory() : l1_(size_t(1) << kL1Bits, nullptr) {
    // Linux: mmap_base = TASK_SIZE - max(128 MiB, stack rlimit) - gap. A fixed
    // 128 MiB plus a 1 MiB guard keeps the layout deterministic.
    mmap_top_ = page_down(kStackTop - (129ull << 20));
}

GuestMemory::~GuestMemory() {
    unmap_range(0, kVaLimit);
    for (uint64_t* t : l1_) std::free(t);
}

uint64_t GuestMemory::entry(uint64_t va) const {
    if (va >= kVaLimit) return 0;
    const uint64_t pfn = va >> 12;
    const uint64_t* t = l1_[pfn >> kL2Bits];
    return t ? t[pfn & ((1u << kL2Bits) - 1)] : 0;
}

void GuestMemory::set_entry(uint64_t va, uint64_t e) {
    const uint64_t pfn = va >> 12;
    uint64_t*& t = l1_[pfn >> kL2Bits];
    if (!t) {
        if (!e) return;
        t = static_cast<uint64_t*>(std::calloc(size_t(1) << kL2Bits, sizeof(uint64_t)));
        if (!t) {
            std::fprintf(stderr, "van-user: out of memory for the guest page table\n");
            std::abort();
        }
    }
    uint64_t& slot = t[pfn & ((1u << kL2Bits) - 1)];
    present_ += (e & kEntPresent ? 1 : 0) - (slot & kEntPresent ? 1 : 0);
    slot = e;
}

int GuestMemory::translate_cb(void* ctx, uint64_t va, uint32_t, van_page* page) {
    const auto* m = static_cast<const GuestMemory*>(ctx);
    const uint64_t e = m->entry(va);
    if (!(e & kEntPresent)) return -1;
    page->host = reinterpret_cast<void*>(e & kPageMask);
    // PROT_READ/WRITE/EXEC have the values of VAN_PROT_READ/WRITE/EXEC.
    page->prot = uint32_t(e & kEntProt);
    return 0;
}

void GuestMemory::invalidate(uint64_t lo, uint64_t hi) {
    if (as_ && hi > lo) van_aspace_invalidate(as_, lo, hi - lo);
}

void GuestMemory::declare_file(uint64_t start, const Vma& v) {
    if (!as_ || (v.flags & MAP_ANONYMOUS) || v.name.empty()) return;
    const uint64_t id = van::hotset::path_id(v.name);
    file_names_.emplace(id, v.name);
    van_aspace_map_file(as_, start, v.end - start, id, v.offset);
}

bool GuestMemory::is_free(uint64_t lo, uint64_t hi) const {
    if (hi <= lo) return true;
    auto it = vmas_.upper_bound(lo);
    if (it != vmas_.begin() && std::prev(it)->second.end > lo) return false;
    return it == vmas_.end() || it->first >= hi;
}

bool GuestMemory::covered(uint64_t lo, uint64_t hi) const {
    uint64_t at = lo;
    auto it = vmas_.upper_bound(lo);
    if (it != vmas_.begin()) --it;
    for (; it != vmas_.end() && at < hi; ++it) {
        if (it->second.end <= at) continue;
        if (it->first > at) return false;
        at = it->second.end;
    }
    return at >= hi;
}

uint64_t GuestMemory::find_free(uint64_t len, uint64_t align) const {
    if (len == 0 || len > mmap_top_) return 0;
    if (align < kPageSize) align = kPageSize;
    uint64_t hi = mmap_top_;
    auto it = vmas_.lower_bound(hi);
    for (;;) {
        uint64_t lo = kMmapMin;
        auto prev = it;
        if (it != vmas_.begin()) {
            prev = std::prev(it);
            lo = std::max(prev->second.end, kMmapMin);
        }
        if (lo < hi && hi - lo >= len) {
            const uint64_t cand = (hi - len) & ~(align - 1);
            if (cand >= lo) return cand;
        }
        if (it == vmas_.begin()) return 0;
        it = prev;
        hi = std::min(hi, prev->first);
    }
}

void GuestMemory::split_at(uint64_t addr) {
    auto it = vmas_.upper_bound(addr);
    if (it == vmas_.begin()) return;
    --it;
    if (it->first >= addr || it->second.end <= addr) return;
    Vma tail = it->second;
    if (!(tail.flags & MAP_ANONYMOUS)) tail.offset += addr - it->first;
    it->second.end = addr;
    vmas_.emplace(addr, tail);
}

void GuestMemory::unmap_range(uint64_t lo, uint64_t hi) {
    if (hi <= lo) return;
    split_at(lo);
    split_at(hi);
    for (auto it = vmas_.lower_bound(lo); it != vmas_.end() && it->first < hi;) it = vmas_.erase(it);
    // The engine must drop its TLB entries and translations before the host
    // pages go away.
    invalidate(lo, hi);
    if (as_) van_aspace_unmap_file(as_, lo, hi - lo);
    std::vector<Run> runs;
    for (uint64_t va = lo; va < hi;) {
        const uint64_t pfn = va >> 12;
        if (!l1_[pfn >> kL2Bits]) {  // skip a whole empty leaf
            va = ((pfn >> kL2Bits) + 1) << (kL2Bits + 12);
            continue;
        }
        const uint64_t e = entry(va);
        if (e & kEntPresent) {
            auto* h = reinterpret_cast<uint8_t*>(e & kPageMask);
            if (!runs.empty() && runs.back().host + runs.back().len == h) runs.back().len += kPageSize;
            else runs.push_back({h, kPageSize});
            set_entry(va, 0);
        }
        va += kPageSize;
    }
    for (const Run& r : runs) ::munmap(r.host, r.len);
}

int64_t GuestMemory::map_fixed_anon(uint64_t addr, uint64_t len, int prot, const std::string& name) {
    const int64_t r = mmap(addr, len, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (r >= 0 && !name.empty()) vmas_[uint64_t(r)].name = name;
    return r;
}

int64_t GuestMemory::mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off,
                          const std::string& name, uint64_t dev, uint64_t ino) {
    if (len == 0) return -EINVAL;
    if (off & (kPageSize - 1)) return -EINVAL;
    const uint64_t size = page_up(len);
    if (size == 0 || size > kVaLimit) return -ENOMEM;
    if (prot & PROT_MTE) return -EINVAL;  // no MTE in the profile
    prot &= PROT_READ | PROT_WRITE | PROT_EXEC;
    const int type = flags & 0x0f;
    if (type != MAP_SHARED && type != MAP_PRIVATE && type != MAP_SHARED_VALIDATE) return -EINVAL;
    const bool shared = type != MAP_PRIVATE;
    const bool anon = flags & MAP_ANONYMOUS;
    const bool fixed = flags & (MAP_FIXED | MAP_FIXED_NOREPLACE);

    uint64_t at;
    if (fixed) {
        if (addr & (kPageSize - 1)) return -EINVAL;
        if (addr < kMmapMin) return -EPERM;
        if (addr + size > kVaLimit || addr + size < addr) return -ENOMEM;
        if ((flags & MAP_FIXED_NOREPLACE) && !(flags & MAP_FIXED) && !is_free(addr, addr + size))
            return -EEXIST;
        at = addr;
    } else {
        const uint64_t hint = page_up(addr);
        if (hint >= kMmapMin && hint + size <= kVaLimit && hint + size > hint &&
            is_free(hint, hint + size))
            at = hint;
        else
            at = find_free(size, kPageSize);
        if (!at) return -ENOMEM;
    }

    // Host backing first, so a failure leaves the guest unchanged.
    uint8_t* host = nullptr;
    uint64_t backed = size;  // bytes with host pages (a file mapping ends at EOF)
    bool host_prot_follows = false;
    if (anon) {
        void* p = ::mmap(nullptr, size, PROT_READ | PROT_WRITE,
                         (shared ? MAP_SHARED : MAP_PRIVATE) | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) return -ENOMEM;
        host = static_cast<uint8_t*>(p);
    } else {
        struct stat st {};
        if (::fstat(fd, &st) != 0) return -errno;
        if (S_ISREG(st.st_mode)) {
            // Whole pages past EOF have no backing: an access faults instead
            // of raising a host SIGBUS inside the engine.
            const uint64_t fsize = uint64_t(st.st_size);
            backed = off >= fsize ? 0 : std::min(size, page_up(fsize - off));
        } else if (S_ISDIR(st.st_mode)) {
            return -ENODEV;
        }
        int hprot = PROT_READ | PROT_WRITE;
        if (shared) {
            hprot = host_prot_for(prot);
            host_prot_follows = true;
        }
        if (backed) {
            void* p = ::mmap(nullptr, backed, hprot, shared ? MAP_SHARED : MAP_PRIVATE, fd, off_t(off));
            if (p == MAP_FAILED) return -errno;
            host = static_cast<uint8_t*>(p);
        } else {
            // Still validate the descriptor's access mode like the kernel does.
            const int acc = ::fcntl(fd, F_GETFL) & O_ACCMODE;
            if (acc == O_WRONLY || (shared && (prot & PROT_WRITE) && acc != O_RDWR)) return -EACCES;
        }
    }

    unmap_range(at, at + size);
    for (uint64_t i = 0; i < backed; i += kPageSize)
        set_entry(at + i, reinterpret_cast<uint64_t>(host + i) | uint64_t(prot) | kEntPresent |
                              (host_prot_follows ? kEntHostProt : 0));
    Vma v;
    v.end = at + size;
    v.prot = prot;
    v.flags = (shared ? MAP_SHARED : MAP_PRIVATE) | (anon ? MAP_ANONYMOUS : 0);
    v.offset = anon ? 0 : off;
    v.dev = dev;
    v.ino = ino;
    v.name = anon ? (shared ? std::string("/dev/zero (deleted)") : std::string()) : name;
    vmas_[at] = v;
    declare_file(at, v);
    return int64_t(at);
}

int64_t GuestMemory::munmap(uint64_t addr, uint64_t len) {
    if ((addr & (kPageSize - 1)) || len == 0) return -EINVAL;
    const uint64_t size = page_up(len);
    if (size == 0 || addr + size > kVaLimit || addr + size < addr) return -EINVAL;
    unmap_range(addr, addr + size);
    return 0;
}

int64_t GuestMemory::mprotect(uint64_t addr, uint64_t len, int prot) {
    if (addr & (kPageSize - 1)) return -EINVAL;
    if (prot & PROT_MTE) return -EINVAL;
    if (prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC | PROT_BTI | PROT_GROWSDOWN | PROT_GROWSUP))
        return -EINVAL;
    prot &= PROT_READ | PROT_WRITE | PROT_EXEC;
    const uint64_t size = page_up(len);
    if (len == 0) return 0;
    if (size == 0 || addr + size > kVaLimit || addr + size < addr) return -ENOMEM;
    const uint64_t hi = addr + size;
    if (!covered(addr, hi)) return -ENOMEM;
    // Shared file pages first: the host may refuse write access.
    for (uint64_t va = addr; va < hi; va += kPageSize) {
        const uint64_t e = entry(va);
        if ((e & kEntPresent) && (e & kEntHostProt)) {
            if (::mprotect(reinterpret_cast<void*>(e & kPageMask), kPageSize, host_prot_for(prot)) != 0)
                return -errno;
        }
    }
    split_at(addr);
    split_at(hi);
    for (auto it = vmas_.lower_bound(addr); it != vmas_.end() && it->first < hi; ++it)
        it->second.prot = prot;
    for (uint64_t va = addr; va < hi; va += kPageSize) {
        const uint64_t e = entry(va);
        if (e & kEntPresent) set_entry(va, (e & ~kEntProt) | uint64_t(prot));
    }
    invalidate(addr, hi);
    return 0;
}

int64_t GuestMemory::mremap(uint64_t old_addr, uint64_t old_len, uint64_t new_len, int flags,
                            uint64_t new_addr) {
    if (old_addr & (kPageSize - 1)) return -EINVAL;
    if (flags & ~(MREMAP_MAYMOVE | MREMAP_FIXED | MREMAP_DONTUNMAP)) return -EINVAL;
    if ((flags & MREMAP_FIXED) && !(flags & MREMAP_MAYMOVE)) return -EINVAL;
    if (flags & MREMAP_DONTUNMAP) return -EINVAL;  // not supported
    const uint64_t old_size = page_up(old_len), new_size = page_up(new_len);
    if (new_size == 0 || old_size == 0) return -EINVAL;  // old_len 0 (duplicate) unsupported
    if (old_addr + old_size > kVaLimit || old_addr + old_size < old_addr) return -EFAULT;
    // The old range must lie inside one mapping.
    auto vit = vmas_.upper_bound(old_addr);
    if (vit == vmas_.begin()) return -EFAULT;
    --vit;
    const uint64_t old_end = old_addr + old_size;
    if (vit->second.end < old_end) return -EFAULT;
    const uint64_t vma_start = vit->first;
    const Vma attrs = vit->second;
    // Growing a file mapping could expose host pages past the end of the
    // file, whose access raises a host SIGBUS inside the engine: refused.
    if (!(attrs.flags & MAP_ANONYMOUS) && new_size > old_size) return -EINVAL;

    uint64_t dest;
    if (flags & MREMAP_FIXED) {
        if (new_addr & (kPageSize - 1)) return -EINVAL;
        if (new_addr < kMmapMin || new_addr + new_size > kVaLimit) return -EINVAL;
        if (new_addr < old_end && old_addr < new_addr + new_size) return -EINVAL;
        dest = new_addr;
    } else if (new_size <= old_size) {
        unmap_range(old_addr + new_size, old_end);
        return int64_t(old_addr);
    } else if (attrs.end == old_end && old_addr + new_size <= kVaLimit &&
               is_free(old_end, old_addr + new_size)) {
        dest = old_addr;  // grow in place
    } else if (flags & MREMAP_MAYMOVE) {
        dest = find_free(new_size, kPageSize);
        if (!dest) return -ENOMEM;
    } else {
        return -ENOMEM;
    }

    // Host side: one host mremap when the old pages are contiguous on the
    // host (keeps shared and file semantics), else a copy into new anonymous
    // memory. The guest address and the host address move independently.
    const uint64_t e0 = entry(old_addr);
    bool contiguous = true;
    for (uint64_t i = 0; i < old_size && contiguous; i += kPageSize) {
        const uint64_t e = entry(old_addr + i);
        contiguous = (e & kEntPresent) && (e & kPageMask) == (e0 & kPageMask) + i;
    }
    std::vector<uint64_t> bits(old_size / kPageSize);
    for (uint64_t i = 0; i < old_size; i += kPageSize) bits[i / kPageSize] = entry(old_addr + i) & ~kPageMask;
    const uint64_t fresh = uint64_t(attrs.prot) | kEntPresent | (bits[0] & kEntHostProt);

    uint8_t* host = nullptr;
    invalidate(old_addr, old_end);
    if (contiguous) {
        void* p = ::mremap(reinterpret_cast<void*>(e0 & kPageMask), old_size, new_size, MREMAP_MAYMOVE);
        if (p == MAP_FAILED) return -errno;
        host = static_cast<uint8_t*>(p);
        // The host pages moved with the mremap: drop the old guest range
        // without unmapping them.
        split_at(old_addr);
        split_at(old_end);
        for (auto it = vmas_.lower_bound(old_addr); it != vmas_.end() && it->first < old_end;)
            it = vmas_.erase(it);
        for (uint64_t i = 0; i < old_size; i += kPageSize) set_entry(old_addr + i, 0);
        if (as_) van_aspace_unmap_file(as_, old_addr, old_size);
    } else {
        void* p = ::mmap(nullptr, new_size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (p == MAP_FAILED) return -ENOMEM;
        host = static_cast<uint8_t*>(p);
        for (uint64_t i = 0; i < std::min(old_size, new_size); i += kPageSize) {
            const uint64_t e = entry(old_addr + i);
            if (e & kEntPresent) std::memcpy(host + i, reinterpret_cast<void*>(e & kPageMask), kPageSize);
            bits[i / kPageSize] &= ~kEntHostProt;  // now private anonymous memory
        }
        unmap_range(old_addr, old_end);  // frees the old host pages
    }
    if (dest != old_addr) unmap_range(dest, dest + new_size);
    for (uint64_t i = 0; i < new_size; i += kPageSize) {
        const uint64_t b = i < old_size ? bits[i / kPageSize] : fresh;
        if (!(b & kEntPresent) && contiguous) continue;
        set_entry(dest + i, reinterpret_cast<uint64_t>(host + i) | (b & ~kPageMask) | kEntPresent);
    }
    Vma v = attrs;
    v.end = dest + new_size;
    if (!(v.flags & MAP_ANONYMOUS)) v.offset = attrs.offset + (old_addr - vma_start);
    if (!contiguous) {
        v.flags = (v.flags & ~MAP_SHARED) | MAP_PRIVATE;
    }
    vmas_[dest] = v;
    declare_file(dest, v);
    return int64_t(dest);
}

int64_t GuestMemory::madvise(uint64_t addr, uint64_t len, int advice) {
    if (addr & (kPageSize - 1)) return -EINVAL;
    const uint64_t size = page_up(len);
    if (len == 0) return 0;
    if (size == 0 || addr + size > kVaLimit || addr + size < addr) return -ENOMEM;
    const uint64_t hi = addr + size;
    bool pass = false;
    switch (advice) {
    case MADV_DONTNEED:
    case MADV_FREE:
    case MADV_REMOVE:
    case MADV_WIPEONFORK:
    case MADV_KEEPONFORK:
        pass = true;
        break;
    case MADV_NORMAL: case MADV_RANDOM: case MADV_SEQUENTIAL: case MADV_WILLNEED:
    case MADV_DONTFORK: case MADV_DOFORK: case MADV_MERGEABLE: case MADV_UNMERGEABLE:
    case MADV_HUGEPAGE: case MADV_NOHUGEPAGE: case MADV_DONTDUMP: case MADV_DODUMP:
    case 20: case 21: case 22: case 23: case 24: case 25:  // COLD PAGEOUT POPULATE_* DONTNEED_LOCKED COLLAPSE
        break;
    default:
        return -EINVAL;
    }
    if (pass) {
        std::vector<Run> runs;
        for (uint64_t va = addr; va < hi; va += kPageSize) {
            const uint64_t e = entry(va);
            if (!(e & kEntPresent)) continue;
            auto* h = reinterpret_cast<uint8_t*>(e & kPageMask);
            if (!runs.empty() && runs.back().host + runs.back().len == h) runs.back().len += kPageSize;
            else runs.push_back({h, kPageSize});
        }
        // The pages may read back as zeros or file contents: drop code
        // translated from them first.
        invalidate(addr, hi);
        for (const Run& r : runs)
            if (::madvise(r.host, r.len, advice) != 0) return -errno;
    }
    return covered(addr, hi) ? 0 : -ENOMEM;
}

int64_t GuestMemory::msync(uint64_t addr, uint64_t len, int flags) {
    if (addr & (kPageSize - 1)) return -EINVAL;
    if (flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) return -EINVAL;
    const uint64_t hi = addr + page_up(len);
    if (hi > kVaLimit || hi < addr) return -ENOMEM;
    if (!covered(addr, hi)) return -ENOMEM;
    for (uint64_t va = addr; va < hi; va += kPageSize) {
        const uint64_t e = entry(va);
        if ((e & kEntPresent) && (e & kEntHostProt))
            ::msync(reinterpret_cast<void*>(e & kPageMask), kPageSize, flags);
    }
    return 0;
}

int64_t GuestMemory::mincore(uint64_t addr, uint64_t len, std::vector<uint8_t>* vec) const {
    if (addr & (kPageSize - 1)) return -EINVAL;
    const uint64_t hi = addr + page_up(len);
    if (hi > kVaLimit || hi < addr) return -ENOMEM;
    if (!covered(addr, hi)) return -ENOMEM;
    vec->clear();
    for (uint64_t va = addr; va < hi; va += kPageSize) vec->push_back((entry(va) & kEntPresent) ? 1 : 0);
    return 0;
}

int64_t GuestMemory::set_anon_name(uint64_t addr, uint64_t len, const std::string& name) {
    if (addr & (kPageSize - 1)) return -EINVAL;
    if (name.size() > 80) return -EINVAL;
    for (unsigned char ch : name)
        if (ch < 0x20 || ch >= 0x7f || ch == '\\' || ch == '`' || ch == '$' || ch == '[' || ch == ']')
            return -EINVAL;
    const uint64_t hi = addr + page_up(len);
    if (len == 0) return 0;
    if (hi > kVaLimit || hi < addr) return -EINVAL;
    if (!covered(addr, hi)) return -ENOMEM;
    // File mappings cannot be named.
    {
        auto it = vmas_.upper_bound(addr);
        if (it != vmas_.begin()) --it;
        for (; it != vmas_.end() && it->first < hi; ++it)
            if (it->second.end > addr && !(it->second.flags & MAP_ANONYMOUS)) return -EBADF;
    }
    split_at(addr);
    split_at(hi);
    for (auto it = vmas_.lower_bound(addr); it != vmas_.end() && it->first < hi; ++it) {
        if (it->second.name == "[stack]" || it->second.name == "[heap]") continue;
        it->second.name = name.empty() ? std::string() : "[anon:" + name + "]";
    }
    return 0;
}

void GuestMemory::set_brk_start(uint64_t brk_start) {
    brk_start_ = brk_cur_ = page_up(brk_start);
}

int64_t GuestMemory::brk(uint64_t addr) {
    if (addr < brk_start_) return int64_t(brk_cur_);
    const uint64_t old_top = page_up(brk_cur_), new_top = page_up(addr);
    if (new_top > old_top) {
        if (new_top > mmap_top_ || !is_free(old_top, new_top)) return int64_t(brk_cur_);
        const int64_t r = mmap(old_top, new_top - old_top, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        if (r < 0) return int64_t(brk_cur_);
        vmas_[old_top].name = "[heap]";
    } else if (new_top < old_top) {
        unmap_range(new_top, old_top);
    }
    brk_cur_ = addr;
    return int64_t(brk_cur_);
}

bool GuestMemory::read(uint64_t va, void* dst, size_t n) const {
    auto* d = static_cast<uint8_t*>(dst);
    while (n) {
        const uint64_t e = entry(va);
        if (!(e & kEntPresent) || !(e & PROT_READ)) return false;
        const size_t chunk = std::min<uint64_t>(n, kPageSize - (va & (kPageSize - 1)));
        std::memcpy(d, reinterpret_cast<const uint8_t*>(e & kPageMask) + (va & (kPageSize - 1)), chunk);
        d += chunk;
        va += chunk;
        n -= chunk;
    }
    return true;
}

bool GuestMemory::write(uint64_t va, const void* src, size_t n) {
    auto* s = static_cast<const uint8_t*>(src);
    // Check every page first, so a fault writes nothing.
    for (uint64_t p = page_down(va); n && p < va + n; p += kPageSize) {
        const uint64_t e = entry(p);
        if (!(e & kEntPresent) || !(e & PROT_WRITE)) return false;
    }
    while (n) {
        const uint64_t e = entry(va);
        const size_t chunk = std::min<uint64_t>(n, kPageSize - (va & (kPageSize - 1)));
        std::memcpy(reinterpret_cast<uint8_t*>(e & kPageMask) + (va & (kPageSize - 1)), s, chunk);
        s += chunk;
        va += chunk;
        n -= chunk;
    }
    return true;
}

bool GuestMemory::poke(uint64_t va, const void* src, size_t n) {
    auto* s = static_cast<const uint8_t*>(src);
    while (n) {
        const uint64_t e = entry(va);
        if (!(e & kEntPresent)) return false;
        const size_t chunk = std::min<uint64_t>(n, kPageSize - (va & (kPageSize - 1)));
        std::memcpy(reinterpret_cast<uint8_t*>(e & kPageMask) + (va & (kPageSize - 1)), s, chunk);
        s += chunk;
        va += chunk;
        n -= chunk;
    }
    return true;
}

int GuestMemory::read_string(uint64_t va, std::string* out, size_t max) const {
    out->clear();
    for (;;) {
        const uint64_t e = entry(va);
        if (!(e & kEntPresent) || !(e & PROT_READ)) return -EFAULT;
        const size_t off = va & (kPageSize - 1);
        const auto* p = reinterpret_cast<const char*>(e & kPageMask) + off;
        const size_t avail = kPageSize - off;
        const void* z = std::memchr(p, 0, avail);
        const size_t take = z ? size_t(static_cast<const char*>(z) - p) : avail;
        if (out->size() + take >= max) return -ENAMETOOLONG;
        out->append(p, take);
        if (z) return 0;
        va += avail;
    }
}

bool GuestMemory::segments(uint64_t va, size_t n, bool for_write, std::vector<iovec>* out) const {
    out->clear();
    const uint64_t need = for_write ? PROT_WRITE : PROT_READ;
    while (n) {
        const uint64_t e = entry(va);
        if (!(e & kEntPresent) || !(e & need)) return false;
        const size_t chunk = std::min<uint64_t>(n, kPageSize - (va & (kPageSize - 1)));
        auto* h = reinterpret_cast<uint8_t*>(e & kPageMask) + (va & (kPageSize - 1));
        if (!out->empty() && static_cast<uint8_t*>(out->back().iov_base) + out->back().iov_len == h)
            out->back().iov_len += chunk;
        else
            out->push_back({h, chunk});
        va += chunk;
        n -= chunk;
    }
    return true;
}

void* GuestMemory::host_addr(uint64_t va) const {
    const uint64_t e = entry(va);
    if (!(e & kEntPresent)) return nullptr;
    return reinterpret_cast<uint8_t*>(e & kPageMask) + (va & (kPageSize - 1));
}

int GuestMemory::page_prot(uint64_t va) const {
    const uint64_t e = entry(va);
    return (e & kEntPresent) ? int(e & kEntProt) : -1;
}

std::string GuestMemory::maps_text() const {
    std::string s;
    char line[256];
    for (const auto& [start, v] : vmas_) {
        int n = std::snprintf(line, sizeof line, "%08llx-%08llx %c%c%c%c %08llx %02x:%02x %llu",
                              static_cast<unsigned long long>(start),
                              static_cast<unsigned long long>(v.end), (v.prot & PROT_READ) ? 'r' : '-',
                              (v.prot & PROT_WRITE) ? 'w' : '-', (v.prot & PROT_EXEC) ? 'x' : '-',
                              (v.flags & MAP_SHARED) ? 's' : 'p',
                              static_cast<unsigned long long>(v.offset), major(dev_t(v.dev)),
                              minor(dev_t(v.dev)), static_cast<unsigned long long>(v.ino));
        s.append(line, size_t(n));
        if (!v.name.empty()) {
            if (n < 73) s.append(size_t(73 - n), ' ');
            s += v.name;
        }
        s += '\n';
    }
    return s;
}

}  // namespace vu
