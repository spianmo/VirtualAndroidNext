// SPDX-License-Identifier: GPL-2.0-or-later
//
// Guest-physical memory as the device models see it: a sorted set of
// non-overlapping regions, each a guest-physical range backed by host memory
// (RAM, the kernel image, goldfish_address_space blocks, ...). Regions need
// not be contiguous; accesses that cross from one region into an adjacent one
// are split, accesses that touch a hole fail.
//
// Thread-safe. A host pointer returned by host_pointer() / host_ranges()
// stays valid until its region is removed; the embedder removes a region only
// when no device can still hold a pointer into it.
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <shared_mutex>
#include <string>
#include <type_traits>
#include <vector>

namespace van::devices {

static_assert(std::endian::native == std::endian::little,
              "guest and host are both little-endian arm64");

struct HostRange {
    uint8_t* data = nullptr;
    size_t size = 0;
};

class GuestMemory {
public:
    enum class Access { ReadOnly, ReadWrite };

    struct Region {
        uint64_t gpa = 0;
        uint64_t size = 0;
        uint8_t* host = nullptr;
        Access access = Access::ReadWrite;
        std::string name;
    };

    GuestMemory() = default;
    GuestMemory(const GuestMemory&) = delete;
    GuestMemory& operator=(const GuestMemory&) = delete;

    // Fails on a zero size, an address overflow, a null host pointer or an
    // overlap with an existing region.
    bool add_region(uint64_t gpa, uint64_t size, void* host, Access access = Access::ReadWrite,
                    std::string name = {});
    // Removes the region that starts at `gpa`.
    bool remove_region(uint64_t gpa);
    std::vector<Region> regions() const;

    // Host pointer for [gpa, gpa + len) if it lies inside one region (and that
    // region is writable when `for_write`), else nullptr. len may be 0.
    uint8_t* host_pointer(uint64_t gpa, uint64_t len, bool for_write) const;

    // Appends the host ranges that cover [gpa, gpa + len), split at region
    // boundaries. Returns false, leaving `out` unchanged, if any byte is
    // unmapped or (for_write) read-only.
    bool host_ranges(uint64_t gpa, uint64_t len, bool for_write, std::vector<HostRange>& out) const;

    // The host memory of `count` buffers (gpas[i], sizes[i]) at one lookup
    // of the region set: each buffer must have a non-zero size and lie inside
    // one region (writable when `for_write`); a buffer whose host memory
    // continues the previous one's extends that range. Appends the ranges and
    // returns `count`, or returns the index of the first buffer that fails,
    // leaving `out` unchanged.
    size_t host_buffers(const uint64_t* gpas, const uint32_t* sizes, size_t count, bool for_write,
                        std::vector<HostRange>& out) const;

    bool read(uint64_t gpa, void* dst, size_t len) const;
    bool write(uint64_t gpa, const void* src, size_t len) const;
    bool fill(uint64_t gpa, uint8_t byte, size_t len) const;

    // Little-endian scalars.
    template <typename T>
    bool load(uint64_t gpa, T& out) const
    {
        static_assert(std::is_trivially_copyable_v<T>);
        return read(gpa, &out, sizeof(T));
    }
    template <typename T>
    bool store(uint64_t gpa, T value) const
    {
        static_assert(std::is_trivially_copyable_v<T>);
        return write(gpa, &value, sizeof(T));
    }

private:
    // Index of the region containing gpa, or -1. Caller holds mutex_.
    long find_locked(uint64_t gpa) const;
    template <typename Fn>
    bool for_each_chunk(uint64_t gpa, uint64_t len, bool for_write, Fn&& fn) const;

    mutable std::shared_mutex mutex_;
    std::vector<Region> regions_;  // sorted by gpa
};

}  // namespace van::devices
