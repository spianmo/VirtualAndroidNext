// SPDX-License-Identifier: GPL-2.0-or-later
//
// goldfish_address_space: register and ping logic ported from the previous
// VirtualAndroid project's hw/android/goldfish_address_space.c, which follows
// the guest driver goldfish_address_space.c (common-modules/virtual-device)
// and the emulator's host-memory allocator protocols. Needed by the stock
// gralloc/mapper ("GoldfishAddressSpaceHostMemoryAllocator").
//
// The device has a 4 KiB register window and an "address area" (8 GiB of
// guest-physical space at area_base). The area is empty; host memory appears
// in it per allocation, through an AddressSpaceMemory the runtime implements
// (it must make the block visible to the guest at area_base + offset, e.g.
// by mapping it into the soft MMU's physical map).
//
// Commands (write COMMAND, result in STATUS as a positive errno):
//   ALLOCATE_BLOCK(BLOCK_SIZE) -> BLOCK_OFFSET/BLOCK_SIZE, DEALLOCATE_BLOCK
//   (BLOCK_OFFSET), GEN_HANDLE -> HANDLE, DESTROY_HANDLE(HANDLE),
//   TELL_PING_INFO_ADDR(HANDLE, PING_INFO_ADDR).
// Ping: writing a handle to PING / PING_WITH_DATA makes the device read that
// handle's ping-info page, run it and write it back. A handle's first ping
// selects its sub-device type (metadata); unknown types get metadata = -1.
// HostMemoryAllocator (type 5): metadata 1 = allocate [offset (guest
// physical), size] (the guest reserved the range with ALLOCATE_BLOCK),
// 2 = unallocate [offset]; result in metadata (0 = ok).
// SharedSlotsHostMemoryAllocator (type 6): metadata 1 = allocate [size]
// -> offset (relative to the area, for the driver's CLAIM_SHARED and mmap),
// size (rounded up to the guest page); 2 = unallocate [offset (guest
// physical)] of a slot of this handle; 3 = supported? (0). Slots come from
// host-owned shared blocks of at least Options::shared_block_size, which
// the device reserves in the area itself; a handle's slots go when it is
// destroyed, and of the shared blocks left empty one is kept.
// Renderer memory (map_user_memory(), gfxstream's vm operation): host memory
// the renderer owns, shown to the guest inside a range it reserved with
// ALLOCATE_BLOCK, until the renderer unmaps it or the guest frees the range.
// Media (type 1, the emulator's host media codecs, only with an
// AddressSpaceMediaHost): the selecting ping's offset (guest physical) is
// the start of a range the guest reserved for its block (kMediaBlockSize:
// parameters, input, output; goldfish_media_utils.cpp), which the device
// backs with host memory; every later ping is a request the host serves on
// the pinging thread, with the device lock released (metadata unchanged),
// under the block's client id (never reused, unlike the handle's number).
#pragma once

#include <condition_variable>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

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
inline constexpr int64_t kMedia = 1;
inline constexpr int64_t kHostMemoryAllocator = 5;
inline constexpr int64_t kSharedSlotsHostMemoryAllocator = 6;
}  // namespace as_type

namespace hma_cmd {
inline constexpr uint64_t kAllocate = 1;
inline constexpr uint64_t kUnallocate = 2;
inline constexpr uint64_t kCheckIfSharedSlotsSupported = 3;  // shared slots only
}  // namespace hma_cmd

inline constexpr uint32_t kAddressSpaceWindowSize = 0x1000;
inline constexpr uint64_t kAddressSpaceAreaSize = uint64_t{8} << 30;
inline constexpr uint32_t kAddressSpaceInvalidHandle = 0xffffffffu;
// struct as_ping_info_internal without data[]: offset, size, metadata (u64),
// version, wait_fd, wait_flags, direction (u32), data_size (u64).
inline constexpr uint32_t kPingInfoSize = 48;
inline constexpr uint32_t kPingInfoDataOffset = 48;

inline constexpr uint64_t kSharedBlockSize = uint64_t{64} << 20;  // the emulator's

// The guest's media block (GoldfishMediaTransportImpl): 4 KiB of
// parameters, 16 MiB of input, 16 MiB of output.
inline constexpr uint64_t kMediaBlockSize = 4096 + (uint64_t{32} << 20);

// The host side of the address area, implemented by the runtime. The device
// calls it with its own lock held.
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
    // Makes [offset, offset + size) of a block returned by map() read as
    // zero (host is its host address); its pages may go back to the system.
    // Any 4 KiB-aligned range. The default writes zeros.
    virtual void discard(uint64_t offset, uint64_t size, void* host);
    // Shows host memory the device does not own (a renderer's) to the guest
    // at area_base + offset until unmap_external(); offset, size and host
    // are multiples of alignment(). The default refuses.
    virtual bool map_external(uint64_t offset, void* host, uint64_t size);
    virtual void unmap_external(uint64_t offset, uint64_t size, void* host);
};

// Anonymous host memory per block. The guest's own MMU never sees it; use it
// until the runtime maps blocks into guest-physical space, and in tests.
class AnonymousAddressSpaceMemory final : public AddressSpaceMemory {
public:
    void* map(uint64_t offset, uint64_t size) override;
    void unmap(uint64_t offset, uint64_t size, void* host) override;
    uint64_t alignment() const override;
};

// The host side of the Media sub-device (the emulator's host media codecs).
// A client is one media block (one handle's selection): its id is the
// device's, from 1, never reused (a reset's new handles reuse the handles'
// numbers, not the ids).
class AddressSpaceMediaHost {
public:
    virtual ~AddressSpaceMediaHost() = default;
    // One request of a client (a codec process), on the thread that wrote
    // PING and without the device lock: metadata as the guest wrote it,
    // block the host memory of its media block (size bytes, at least
    // kMediaBlockSize), valid until the call returns. The device does not
    // serialise them (the stock guest driver writes PING under its own
    // device-wide lock, so its pings come one at a time).
    virtual void ping(uint64_t client, uint64_t metadata, uint8_t* block, uint64_t size) = 0;
    // The client's block is gone (DESTROY_HANDLE, DEALLOCATE_BLOCK of its
    // range, reset): drop what it had. Never during a ping of the client,
    // once per client; its memory is freed afterwards. Without the device
    // lock.
    virtual void close(uint64_t client) = 0;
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
        // Smallest shared block of the shared-slots sub-device (a multiple
        // of the host memory's alignment).
        uint64_t shared_block_size = kSharedBlockSize;
    };

    // `host_memory` must outlive the device.
    GoldfishAddressSpace(const GuestMemory& memory, AddressSpaceMemory& host_memory, Options options);
    ~GoldfishAddressSpace() override;

    uint64_t mmio_read(uint64_t offset, unsigned size) override;
    void mmio_write(uint64_t offset, unsigned size, uint64_t value) override;

    // Host address of a guest-physical address inside host memory of the
    // area (an allocator block, a shared block, renderer memory), or
    // nullptr. One byte: an access of more uses host_range(). Any thread.
    void* host_address(uint64_t gpa) const;

    // Host address of [gpa, gpa + size) when one allocation backs all of
    // it: an allocator block, renderer memory or one slot of a shared
    // block; nullptr for size 0, a shared block's free space or a range
    // that leaves its allocation (the blocks of the runtime's area are
    // adjacent host memory, so a range over two of them must not pass).
    // Valid until that allocation is freed. Any thread (the renderer's
    // DMA, the services' writes into the area).
    void* host_range(uint64_t gpa, uint64_t size) const;

    // Renderer memory (gfxstream's map_user_memory): host at guest-physical
    // gpa, which must lie inside one range the guest reserved
    // (ALLOCATE_BLOCK) without host memory there yet; gpa, size and host
    // are multiples of the host memory's alignment. False if refused. It
    // stays until unmap_user_memory() or until the guest frees the range
    // (later unmaps then do nothing). Any thread.
    bool map_user_memory(uint64_t gpa, void* host, uint64_t size);
    bool unmap_user_memory(uint64_t gpa);

    // The Media sub-device's host; nullptr (the default): type 1 is not
    // provided. Detaching waits (at most 2 s) until no call of the old host
    // runs, then the device never calls it again (close() is not called for
    // the clients that remain: the host's own teardown drops them). False
    // if a call of the old host still runs after the 2 s: the caller must
    // keep the host alive (it returns on its own). Any thread.
    bool set_media_host(AddressSpaceMediaHost* host);

    // Device reset: all blocks, ranges and handles are released (the media
    // host's close() for each media block).
    void reset();

    uint64_t area_base() const { return options_.area_base; }
    uint64_t area_size() const { return options_.area_size; }
    size_t handle_count() const;
    size_t block_count() const;  // allocator blocks, shared blocks and renderer memory
    size_t range_count() const;  // the guest's ranges and the shared blocks'
    size_t shared_block_count() const;
    size_t slot_count() const;
    size_t media_block_count() const;

private:
    struct Context {
        uint64_t ping_info_addr = 0;
        int64_t type = as_type::kNone;
    };
    enum class Kind : uint8_t {
        Allocator,  // HostMemoryAllocator, in a guest range
        Shared,     // a shared block of the shared-slots sub-device, in its own range
        External,   // renderer memory, in a guest range
        Media,      // a media block, in a guest range
    };
    // A client's media block: freed when nothing pings it (busy == 0)
    // after it was released (dead), which takes it from its handle.
    struct Media {
        uint64_t offset = 0;  // area offset of its Block
        uint32_t handle = 0;
        uint32_t busy = 0;
        bool dead = false;
    };
    struct Block {
        uint64_t size = 0;
        uint32_t handle = 0;  // Allocator: the handle that allocated it
        uint64_t client = 0;  // Media: its client
        void* host = nullptr;
        Kind kind = Kind::Allocator;
        std::map<uint64_t, uint64_t> free;  // Shared: free area offset -> size
    };
    struct Range {
        uint64_t size = 0;
        bool host = false;  // the device's (a shared block, a media block a reset left to its ping), not the guest's
    };
    struct Slot {
        uint64_t size = 0;
        uint32_t handle = 0;
        uint64_t block = 0;  // area offset of its shared block
    };

    uint32_t run_command_locked(uint32_t cmd);
    void ping_locked(uint32_t handle, std::unique_lock<std::mutex>& lock);
    bool select_media_locked(uint32_t handle, const PingInfo& info);
    void media_ping_locked(uint32_t handle, uint64_t metadata, std::unique_lock<std::mutex>& lock);
    void release_media_locked(uint64_t client);
    void release_handle_media_locked(uint32_t handle);
    void finish_media_locked(std::map<uint64_t, Media>::iterator it);
    // The media host's close() for the blocks released under the lock.
    void run_closes(std::unique_lock<std::mutex>& lock);
    uint64_t hma_locked(uint32_t handle, const PingInfo& info);
    uint64_t shared_slots_locked(uint32_t handle, PingInfo& info);
    bool alloc_range_locked(uint64_t size, bool host, uint64_t& offset);
    bool fits_guest_range_locked(uint64_t offset, uint64_t size) const;
    bool add_block_locked(uint32_t handle, uint64_t offset, uint64_t size, Kind kind);
    void free_block_locked(std::map<uint64_t, Block>::iterator it);
    void free_blocks_locked(bool by_handle, uint32_t handle, uint64_t start, uint64_t end);
    bool alloc_slot_locked(uint32_t handle, uint64_t& size, uint64_t& offset);
    bool free_slot_locked(uint32_t handle, uint64_t offset);
    void release_slot_locked(std::map<uint64_t, Slot>::iterator it);
    void free_empty_shared_blocks_locked(size_t keep);
    void reset_locked();
    uint64_t align_up(uint64_t value) const;
    uint64_t guest_page_locked() const;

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
    std::map<uint64_t, Range> ranges_;  // area offset -> range (ALLOCATE_BLOCK, shared blocks)
    std::map<uint64_t, Block> blocks_;  // area offset -> host memory
    std::map<uint64_t, Slot> slots_;    // area offset -> shared-slots allocation
    std::map<uint64_t, Media> media_;                   // client id -> its media block (live and dead)
    std::unordered_map<uint32_t, uint64_t> media_ids_;  // handle -> its live block's client id
    uint64_t next_media_id_ = 1;                        // never reset
    AddressSpaceMediaHost* media_host_ = nullptr;
    uint32_t media_calls_ = 0;           // threads inside the media host
    std::condition_variable media_idle_;
    std::vector<uint64_t> pending_close_;  // released media blocks' clients
};

}  // namespace van::devices::goldfish
