// SPDX-License-Identifier: GPL-2.0-or-later
//
// goldfish_address_space: register and ping logic ported from the previous
// VirtualAndroid project's hw/android/goldfish_address_space.c, which follows
// the guest driver goldfish_address_space.c (common-modules/virtual-device)
// and the emulator's host-memory allocator protocol. Needed by the stock
// gralloc/mapper ("GoldfishAddressSpaceHostMemoryAllocator").
//
// The device has a 4 KiB register window and an "address area" (8 GiB of
// guest-physical space at area_base). The area is empty; host memory appears
// in it per HostMemoryAllocator allocation, through an AddressSpaceMemory the
// runtime implements (it must make the block visible to the guest at
// area_base + offset, e.g. by mapping it into the soft MMU's physical map).
//
// Commands (write COMMAND, result in STATUS as a positive errno):
//   ALLOCATE_BLOCK(BLOCK_SIZE) -> BLOCK_OFFSET/BLOCK_SIZE, DEALLOCATE_BLOCK
//   (BLOCK_OFFSET), GEN_HANDLE -> HANDLE, DESTROY_HANDLE(HANDLE),
//   TELL_PING_INFO_ADDR(HANDLE, PING_INFO_ADDR).
// Ping: writing a handle to PING / PING_WITH_DATA makes the device read that
// handle's ping-info page, run it and write it back. A handle's first ping
// selects its sub-device type (metadata); unknown types get metadata = -1.
// HostMemoryAllocator (type 5): metadata 1 = allocate [offset (guest
// physical), size], 2 = unallocate [offset]; result in metadata (0 = ok).
#pragma once

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "van/devices/guest_memory.h"
#include "van/devices/mmio.h"

namespace van::devices::goldfish {

namespace as_reg {
inline constexpr uint32_t kCommand = 0;
inline constexpr uint32_t kStatus = 4;
inline constexpr uint32_t kGuestPageSize = 8;
inline constexpr uint32_t kBlockSizeLow = 12;
inline constexpr uint32_t kBlockSizeHigh = 16;
inline constexpr uint32_t kBlockOffsetLow = 20;
inline constexpr uint32_t kBlockOffsetHigh = 24;
inline constexpr uint32_t kPing = 28;
inline constexpr uint32_t kPingInfoAddrLow = 32;
inline constexpr uint32_t kPingInfoAddrHigh = 36;
inline constexpr uint32_t kHandle = 40;
inline constexpr uint32_t kPhysStartLow = 44;
inline constexpr uint32_t kPhysStartHigh = 48;
inline constexpr uint32_t kPingWithData = 52;
}  // namespace as_reg

namespace as_cmd {
inline constexpr uint32_t kAllocateBlock = 1;
inline constexpr uint32_t kDeallocateBlock = 2;
inline constexpr uint32_t kGenHandle = 3;
inline constexpr uint32_t kDestroyHandle = 4;
inline constexpr uint32_t kTellPingInfoAddr = 5;
}  // namespace as_cmd

// The emulator's AddressSpaceDeviceType values.
namespace as_type {
inline constexpr int64_t kNone = -1;
inline constexpr int64_t kGraphics = 0;
inline constexpr int64_t kHostMemoryAllocator = 5;
}  // namespace as_type

namespace hma_cmd {
inline constexpr uint64_t kAllocate = 1;
inline constexpr uint64_t kUnallocate = 2;
}  // namespace hma_cmd

inline constexpr uint32_t kAddressSpaceWindowSize = 0x1000;
inline constexpr uint64_t kAddressSpaceAreaSize = uint64_t{8} << 30;
inline constexpr uint32_t kAddressSpaceInvalidHandle = 0xffffffffu;
// struct as_ping_info_internal without data[]: offset, size, metadata (u64),
// version, wait_fd, wait_flags, direction (u32), data_size (u64).
inline constexpr uint32_t kPingInfoSize = 48;
inline constexpr uint32_t kPingInfoDataOffset = 48;

// The host side of the address area, implemented by the runtime.
class AddressSpaceMemory {
public:
    virtual ~AddressSpaceMemory() = default;
    // Backs [offset, offset + size) of the area with zero-filled host memory
    // that the guest sees at area_base + offset. Returns its host address,
    // or nullptr. offset and size are multiples of alignment().
    virtual void* map(uint64_t offset, uint64_t size) = 0;
    // Releases a block returned by map().
    virtual void unmap(uint64_t offset, uint64_t size, void* host) = 0;
    // Block granularity (the host page size the mapping needs).
    virtual uint64_t alignment() const = 0;
};

// Anonymous host memory per block. The guest's own MMU never sees it; use it
// until the runtime maps blocks into guest-physical space, and in tests.
class AnonymousAddressSpaceMemory final : public AddressSpaceMemory {
public:
    void* map(uint64_t offset, uint64_t size) override;
    void unmap(uint64_t offset, uint64_t size, void* host) override;
    uint64_t alignment() const override;
};

struct PingInfo {
    uint64_t offset = 0;  // guest physical (the driver adds the area base)
    uint64_t size = 0;
    uint64_t metadata = 0;
    uint32_t version = 0;
    uint32_t wait_fd = 0;
    uint32_t wait_flags = 0;
    uint32_t direction = 0;
    uint64_t data_size = 0;
};

class GoldfishAddressSpace final : public MmioDevice {
public:
    struct Options {
        uint64_t area_base = 0;  // guest-physical address of the area
        uint64_t area_size = kAddressSpaceAreaSize;
        uint32_t max_handles = 4096;
    };

    // `host_memory` must outlive the device.
    GoldfishAddressSpace(const GuestMemory& memory, AddressSpaceMemory& host_memory, Options options);
    ~GoldfishAddressSpace() override;

    uint64_t mmio_read(uint64_t offset, unsigned size) override;
    void mmio_write(uint64_t offset, unsigned size, uint64_t value) override;

    // Host address of a guest-physical address inside a host memory block,
    // or nullptr. Any thread (the renderer's DMA path).
    void* host_address(uint64_t gpa) const;

    // Device reset: all blocks, ranges and handles are released.
    void reset();

    uint64_t area_base() const { return options_.area_base; }
    uint64_t area_size() const { return options_.area_size; }
    size_t handle_count() const;
    size_t block_count() const;
    size_t range_count() const;

private:
    struct Context {
        uint64_t ping_info_addr = 0;
        int64_t type = as_type::kNone;
    };
    struct Block {
        uint64_t size = 0;
        uint32_t handle = 0;
        void* host = nullptr;
    };

    uint32_t run_command_locked(uint32_t cmd);
    void ping_locked(uint32_t handle);
    uint64_t hma_locked(uint32_t handle, const PingInfo& info);
    bool alloc_range_locked(uint64_t size, uint64_t& offset);
    bool add_block_locked(uint32_t handle, uint64_t offset, uint64_t size);
    void free_block_locked(std::map<uint64_t, Block>::iterator it);
    void free_blocks_locked(bool by_handle, uint32_t handle, uint64_t start, uint64_t end);
    void reset_locked();
    uint64_t align_up(uint64_t value) const;

    const GuestMemory& memory_;
    AddressSpaceMemory& host_memory_;
    Options options_;

    mutable std::mutex mutex_;
    uint32_t status_ = 0;
    uint32_t guest_page_size_ = 0;
    uint64_t block_size_ = 0;
    uint64_t block_offset_ = 0;
    uint64_t ping_info_addr_ = 0;
    uint32_t handle_ = 0;
    uint64_t phys_start_ = 0;
    uint32_t next_handle_ = 0;
    std::unordered_map<uint32_t, Context> contexts_;
    std::map<uint64_t, uint64_t> ranges_;  // area offset -> size (ALLOCATE_BLOCK)
    std::map<uint64_t, Block> blocks_;     // area offset -> host block
};

}  // namespace van::devices::goldfish
