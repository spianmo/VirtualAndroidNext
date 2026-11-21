// SPDX-License-Identifier: GPL-2.0-or-later
//
// Device memory: the guest-physical memory outside RAM that host devices
// provide, today the goldfish_address_space area (0x8_0000_0000, 8 GiB).
//
// Blocks of the goldfish_address_space host-memory allocator come from one
// arena that mirrors the area: area offset N is arena offset N. On Linux the
// arena is a memfd mapped once, so the kernel can map a block into a host
// process (UML's ptrace-mode stubs) from the file and the engine reads it at
// the arena's address. A block reads as zero when it is mapped (its pages
// are returned to the system when it is mapped and when it is unmapped).
// Other host memory (a renderer's) joins with add_external(); it has no
// file.
//
// A page of the area that no block backs has no host memory: lookup()
// gives prot 0 and, on Linux, an empty sealed memfd (fault_fd()) as its
// file, so a host process that maps it takes SIGBUS on every access, as the
// engine does.
//
// lookup() is what the kernel's page provider and phys_mapping() ask; it is
// lock-protected and never blocks for long. generation() increases on every
// map and unmap, so the kernel drops what it cached of device memory (the
// engine's TLB; the host mappings of UML's ptrace and seccomp modes, which
// may map a page before its block exists).
#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>

#include "van/devices/goldfish/address_space.h"

namespace van::runtime {

class DeviceMemory final : public devices::goldfish::AddressSpaceMemory {
public:
    struct Info {
        void* host = nullptr;    // host address of phys's page
        uint64_t size = 0;       // bytes valid from host on
        int fd = -1;             // backing file, or -1
        uint64_t fd_offset = 0;  // offset of host in fd
        uint32_t prot = 0;       // kProt*
    };
    static constexpr uint32_t kProtRead = 1;
    static constexpr uint32_t kProtWrite = 2;
    static constexpr uint32_t kProtExec = 4;

    DeviceMemory(uint64_t area_base, uint64_t area_size);
    ~DeviceMemory() override;
    DeviceMemory(const DeviceMemory&) = delete;
    DeviceMemory& operator=(const DeviceMemory&) = delete;

    // Creates the arena (a memfd on Linux, anonymous memory elsewhere) and,
    // on Linux, the fault backing.
    bool init(std::string* error);

    // AddressSpaceMemory (the goldfish_address_space model's blocks).
    void* map(uint64_t offset, uint64_t size) override;
    void unmap(uint64_t offset, uint64_t size, void* host) override;
    uint64_t alignment() const override { return page_size_; }

    // Host memory that is not the arena's, visible at guest-physical gpa
    // (inside the area, not overlapping a block). Any thread.
    bool add_external(uint64_t gpa, void* host, uint64_t size, uint32_t prot);
    bool remove_external(uint64_t gpa);

    // The backing of the 4 KiB page that holds phys: false outside the
    // area. Inside it a page no block backs has prot 0, no host address,
    // and fault_fd() at the page's area offset as its file (-1 when there
    // is none). Any thread.
    bool lookup(uint64_t phys, Info& out) const;
    uint64_t generation() const { return generation_.load(std::memory_order_acquire); }

    uint64_t area_base() const { return area_base_; }
    uint64_t area_size() const { return area_size_; }
    int arena_fd() const { return fd_; }
    // An empty file that never grows: every access through a mapping of it
    // is SIGBUS. -1 when the arena has no file.
    int fault_fd() const { return fault_fd_; }
    uint8_t* arena() const { return arena_; }
    size_t block_count() const;

private:
    struct Block {
        uint64_t size = 0;
        uint8_t* host = nullptr;
        int fd = -1;
        uint64_t fd_offset = 0;
        uint32_t prot = 0;
        bool external = false;
    };
    bool overlaps_locked(uint64_t gpa, uint64_t size) const;
    void release(uint64_t offset, uint64_t size);

    const uint64_t area_base_;
    const uint64_t area_size_;
    uint64_t page_size_ = 4096;
    int fd_ = -1;
    int fault_fd_ = -1;
    uint8_t* arena_ = nullptr;
    mutable std::mutex mutex_;
    std::map<uint64_t, Block> blocks_;  // guest-physical base -> block
    std::atomic<uint64_t> generation_{0};
};

}  // namespace van::runtime
