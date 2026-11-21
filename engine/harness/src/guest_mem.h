// SPDX-License-Identifier: GPL-2.0-or-later
//
// The guest address space of van-user: a 39-bit guest virtual address space
// whose 4 KiB pages are backed by host pages at unrelated host addresses
// (guest VA != host VA), with Linux's mmap/munmap/mprotect/mremap/brk
// semantics implemented on top. Each present guest page owns its host page.
#pragma once

#include <sys/types.h>
#include <sys/uio.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "van/engine.h"

namespace vu {

constexpr uint64_t kPageSize = 4096;
constexpr uint64_t kPageMask = ~(kPageSize - 1);
// The guest kernel's user address space is 39 bits.
constexpr uint64_t kVaLimit = 1ull << 39;
constexpr uint64_t kMmapMin = 0x10000;
// Linux arm64 places the stack at the top of the user range and ET_DYN
// executables at two thirds of it (ELF_ET_DYN_BASE).
constexpr uint64_t kStackTop = kVaLimit - 16 * kPageSize;
constexpr uint64_t kDynBase = (2 * kVaLimit / 3) & kPageMask;

inline uint64_t page_down(uint64_t v) { return v & kPageMask; }
inline uint64_t page_up(uint64_t v) { return (v + kPageSize - 1) & kPageMask; }
// Syscall arguments may carry a tag in the top byte (TBI); the kernel drops it.
inline uint64_t untag(uint64_t v) { return v & 0x00ffffffffffffffull; }

struct Vma {
    uint64_t end = 0;
    int prot = 0;          // guest PROT_READ/WRITE/EXEC
    int flags = 0;         // MAP_SHARED or MAP_PRIVATE, MAP_ANONYMOUS
    uint64_t offset = 0;   // file offset of the first page
    uint64_t dev = 0;
    uint64_t ino = 0;
    std::string name;      // file path, [stack], [heap], [anon:<name>]
};

class GuestMemory {
public:
    GuestMemory();
    ~GuestMemory();
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    // The engine address space to invalidate when mappings change (may be null).
    void attach(van_aspace* as) { as_ = as; }
    // van_mmu_ops.translate.
    static int translate_cb(void* ctx, uint64_t va, uint32_t access, van_page* page);

    // Linux semantics; each returns the result or -errno. fd < 0 with
    // MAP_ANONYMOUS. 'name', 'dev', 'ino' describe a file for /proc/self/maps.
    int64_t mmap(uint64_t addr, uint64_t len, int prot, int flags, int fd, uint64_t off,
                 const std::string& name = {}, uint64_t dev = 0, uint64_t ino = 0);
    int64_t munmap(uint64_t addr, uint64_t len);
    int64_t mprotect(uint64_t addr, uint64_t len, int prot);
    int64_t mremap(uint64_t old_addr, uint64_t old_len, uint64_t new_len, int flags,
                   uint64_t new_addr);
    int64_t madvise(uint64_t addr, uint64_t len, int advice);
    int64_t msync(uint64_t addr, uint64_t len, int flags);
    int64_t mincore(uint64_t addr, uint64_t len, std::vector<uint8_t>* vec) const;
    // PR_SET_VMA_ANON_NAME (empty name clears it).
    int64_t set_anon_name(uint64_t addr, uint64_t len, const std::string& name);
    // brk(2): the program break starts at brk_start (page aligned).
    void set_brk_start(uint64_t brk_start);
    int64_t brk(uint64_t addr);
    uint64_t brk_current() const { return brk_cur_; }
    // A named private anonymous mapping at a fixed address (stack, trampoline).
    int64_t map_fixed_anon(uint64_t addr, uint64_t len, int prot, const std::string& name);

    // Accessors checked against the guest permissions (false = EFAULT).
    bool read(uint64_t va, void* dst, size_t n) const;
    bool write(uint64_t va, const void* src, size_t n);
    // Writes ignoring permissions (loader); false when a page is absent.
    bool poke(uint64_t va, const void* src, size_t n);
    // Reads a NUL-terminated string: 0, -EFAULT or -ENAMETOOLONG.
    int read_string(uint64_t va, std::string* out, size_t max) const;
    // Host segments of [va, va+n) for an access of that kind (adjacent host
    // pages merged); false on a hole or a missing permission.
    bool segments(uint64_t va, size_t n, bool for_write, std::vector<iovec>* out) const;
    // Host address of the byte at va when its page is present (any
    // permission), else null. For futex words and diagnostics.
    void* host_addr(uint64_t va) const;
    // Guest permissions of the page at va, or -1 when it is absent.
    int page_prot(uint64_t va) const;

    // /proc/self/maps text.
    std::string maps_text() const;
    // Paths of the file mappings declared to the engine, by file id
    // (van::hotset::path_id of the guest path); never shrinks.
    const std::map<uint64_t, std::string>& file_names() const { return file_names_; }
    const std::map<uint64_t, Vma>& vmas() const { return vmas_; }
    // A free range of len bytes, top-down below the mmap base; 0 if none.
    uint64_t find_free(uint64_t len, uint64_t align) const;
    bool is_free(uint64_t lo, uint64_t hi) const;
    size_t present_pages() const { return present_; }

private:
    uint64_t entry(uint64_t va) const;
    void set_entry(uint64_t va, uint64_t e);
    void split_at(uint64_t addr);
    void unmap_range(uint64_t lo, uint64_t hi);
    bool covered(uint64_t lo, uint64_t hi) const;
    void invalidate(uint64_t lo, uint64_t hi);
    // Declares the file mapping at start to the engine (file identity of code).
    void declare_file(uint64_t start, const Vma& v);

    static constexpr unsigned kL2Bits = 13;
    static constexpr unsigned kL1Bits = 39 - 12 - kL2Bits;
    std::vector<uint64_t*> l1_;
    std::map<uint64_t, Vma> vmas_;  // keyed by start; never overlapping
    std::map<uint64_t, std::string> file_names_;
    van_aspace* as_ = nullptr;
    uint64_t mmap_top_ = 0;
    uint64_t brk_start_ = 0;
    uint64_t brk_cur_ = 0;
    size_t present_ = 0;
};

}  // namespace vu
