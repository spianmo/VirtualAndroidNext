// SPDX-License-Identifier: GPL-2.0-or-later
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include "check.h"
#include "fake_guest.h"
#include "van/devices/goldfish/address_space.h"

using namespace van::devices;
using namespace van::devices::goldfish;
using van_test::FakeGuest;

namespace {

constexpr uint64_t kAreaBase = 0x800000000ull;

class RecordingMemory final : public AddressSpaceMemory {
public:
    void* map(uint64_t offset, uint64_t size) override
    {
        if (fail_next) {
            fail_next = false;
            return nullptr;
        }
        auto block = std::make_unique<uint8_t[]>(size);
        std::memset(block.get(), 0, size);
        void* p = block.get();
        blocks[offset] = std::move(block);
        maps++;
        return p;
    }
    void unmap(uint64_t offset, uint64_t, void* host) override
    {
        if (blocks.count(offset) && blocks[offset].get() == host) blocks.erase(offset);
        unmaps++;
    }
    uint64_t alignment() const override { return 4096; }
    void discard(uint64_t offset, uint64_t size, void* host) override
    {
        discards.push_back({offset, size});
        std::memset(host, 0, size);
    }
    bool map_external(uint64_t offset, void* host, uint64_t size) override
    {
        if (refuse_external) return false;
        externals[offset] = {host, size};
        return true;
    }
    void unmap_external(uint64_t offset, uint64_t size, void* host) override
    {
        auto it = externals.find(offset);
        if (it != externals.end() && it->second.first == host && it->second.second == size) externals.erase(it);
        external_unmaps++;
    }

    std::map<uint64_t, std::unique_ptr<uint8_t[]>> blocks;
    std::map<uint64_t, std::pair<void*, uint64_t>> externals;
    std::vector<std::pair<uint64_t, uint64_t>> discards;
    int maps = 0;
    int unmaps = 0;
    int external_unmaps = 0;
    bool fail_next = false;
    bool refuse_external = false;
};

// The guest side of goldfish_address_space.c.
struct AsDriver {
    AsDriver(FakeGuest& guest, GoldfishAddressSpace& device) : g(guest), dev(device) {}
    FakeGuest& g;
    GoldfishAddressSpace& dev;

    void w(uint32_t off, uint32_t v) { dev.mmio_write(off, 4, v); }
    uint32_t r(uint32_t off) { return static_cast<uint32_t>(dev.mmio_read(off, 4)); }
    int run(uint32_t cmd)
    {
        w(as_reg::kCommand, cmd);
        return -static_cast<int>(r(as_reg::kStatus));
    }

    void probe()
    {
        w(as_reg::kGuestPageSize, 4096);
        w(as_reg::kPhysStartLow, static_cast<uint32_t>(kAreaBase));
        w(as_reg::kPhysStartHigh, static_cast<uint32_t>(kAreaBase >> 32));
    }

    struct File {
        uint32_t handle = kAddressSpaceInvalidHandle;
        uint64_t ping = 0;
    };

    // as_open().
    bool open(File& f)
    {
        f.ping = g.alloc(4096, 4096);
        run(as_cmd::kGenHandle);
        f.handle = r(as_reg::kHandle);
        if (f.handle == kAddressSpaceInvalidHandle) return false;
        w(as_reg::kHandle, f.handle);
        w(as_reg::kPingInfoAddrLow, static_cast<uint32_t>(f.ping));
        w(as_reg::kPingInfoAddrHigh, static_cast<uint32_t>(f.ping >> 32));
        run(as_cmd::kTellPingInfoAddr);
        const uint64_t back = r(as_reg::kPingInfoAddrLow) | (uint64_t{r(as_reg::kPingInfoAddrHigh)} << 32);
        return back == f.ping;
    }

    void release(const File& f)
    {
        w(as_reg::kHandle, f.handle);
        run(as_cmd::kDestroyHandle);
    }

    // as_ioctl_allocate_block_locked_impl().
    int allocate(uint64_t& size, uint64_t& offset)
    {
        w(as_reg::kBlockSizeLow, static_cast<uint32_t>(size));
        w(as_reg::kBlockSizeHigh, static_cast<uint32_t>(size >> 32));
        const int res = run(as_cmd::kAllocateBlock);
        if (!res) {
            offset = r(as_reg::kBlockOffsetLow) | (uint64_t{r(as_reg::kBlockOffsetHigh)} << 32);
            size = r(as_reg::kBlockSizeLow) | (uint64_t{r(as_reg::kBlockSizeHigh)} << 32);
        }
        return res;
    }

    int deallocate(uint64_t offset)
    {
        w(as_reg::kBlockOffsetLow, static_cast<uint32_t>(offset));
        w(as_reg::kBlockOffsetHigh, static_cast<uint32_t>(offset >> 32));
        return run(as_cmd::kDeallocateBlock);
    }

    // as_ioctl_ping_impl(): offset is relative to the area; the driver
    // adds the area base and copies offset and size back unchanged. Returns
    // metadata.
    uint64_t ping(const File& f, uint64_t offset, uint64_t size, uint64_t metadata)
    {
        g.put<uint64_t>(f.ping, offset + kAreaBase);
        g.put<uint64_t>(f.ping + 8, size);
        g.put<uint64_t>(f.ping + 16, metadata);
        g.put<uint32_t>(f.ping + 24, 1);
        g.put<uint64_t>(f.ping + 40, 0);
        w(as_reg::kPing, f.handle);
        return g.get<uint64_t>(f.ping + 16);
    }
    uint64_t ping_offset(const File& f) { return g.get<uint64_t>(f.ping); }
    uint64_t ping_size(const File& f) { return g.get<uint64_t>(f.ping + 8); }

    // GoldfishAddressSpaceHostMemoryAllocator(true).hostMalloc(): the
    // allocation answers the area offset to claim and map.
    bool slot_malloc(const File& f, uint64_t size, uint64_t& offset, uint64_t& got)
    {
        if (ping(f, 0, size, hma_cmd::kAllocate) != 0) return false;
        offset = ping_offset(f);
        got = ping_size(f);
        return true;
    }
    // hostFree(): the area offset, which the driver turns guest-physical.
    uint64_t slot_free(const File& f, uint64_t offset) { return ping(f, offset, 0, hma_cmd::kUnallocate); }
};

constexpr uint64_t kSharedBlock = 64 * 1024;  // small shared blocks for the tests

struct Rig {
    FakeGuest g;
    RecordingMemory host;
    GoldfishAddressSpace dev{g.memory, host,
                             GoldfishAddressSpace::Options{kAreaBase, kAddressSpaceAreaSize, 4, kSharedBlock}};
    AsDriver guest{g, dev};
};

}  // namespace

TEST(registers_read_back)
{
    Rig rig;
    rig.guest.probe();
    CHECK_EQ(rig.guest.r(as_reg::kGuestPageSize), 4096u);
    CHECK_EQ(rig.guest.r(as_reg::kPhysStartHigh), 8u);
    CHECK_EQ(rig.guest.r(as_reg::kPhysStartLow), 0u);
    CHECK_EQ(rig.dev.area_base(), kAreaBase);
}

TEST(handles_and_ping_info)
{
    Rig rig;
    rig.guest.probe();
    AsDriver::File a, b;
    REQUIRE(rig.guest.open(a));
    REQUIRE(rig.guest.open(b));
    CHECK(a.handle != b.handle);
    CHECK_EQ(rig.dev.handle_count(), 2u);
    rig.guest.release(a);
    CHECK_EQ(rig.dev.handle_count(), 1u);
    // max_handles = 4.
    AsDriver::File f[4];
    REQUIRE(rig.guest.open(f[0]));
    REQUIRE(rig.guest.open(f[1]));
    REQUIRE(rig.guest.open(f[2]));
    CHECK(!rig.guest.open(f[3]));
    CHECK_EQ(rig.guest.r(as_reg::kStatus), static_cast<uint32_t>(ENOMEM));
    // TELL_PING_INFO_ADDR on an unknown handle.
    rig.guest.w(as_reg::kHandle, 1000);
    CHECK_EQ(rig.guest.run(as_cmd::kTellPingInfoAddr), -EINVAL);
    CHECK_EQ(rig.guest.run(99), -EINVAL);
}

TEST(block_ranges)
{
    Rig rig;
    rig.guest.probe();
    uint64_t size = 5000, off_a = 0;
    REQUIRE(rig.guest.allocate(size, off_a) == 0);
    CHECK_EQ(size, 8192u);  // rounded up to the host alignment
    CHECK_EQ(off_a, 0u);
    uint64_t size_b = 4096, off_b = 0;
    REQUIRE(rig.guest.allocate(size_b, off_b) == 0);
    CHECK_EQ(off_b, 8192u);
    CHECK_EQ(rig.guest.deallocate(off_a), 0);
    uint64_t size_c = 4096, off_c = 0;
    REQUIRE(rig.guest.allocate(size_c, off_c) == 0);
    CHECK_EQ(off_c, 0u);  // first fit reuses the hole
    CHECK_EQ(rig.guest.deallocate(12345), -EINVAL);
    uint64_t huge = kAddressSpaceAreaSize, off = 0;
    CHECK_EQ(rig.guest.allocate(huge, off), -ENOMEM);
    uint64_t zero = 0;
    CHECK_EQ(rig.guest.allocate(zero, off), -ENOMEM);
    CHECK_EQ(rig.dev.range_count(), 2u);
}

TEST(host_memory_allocator_pings)
{
    Rig rig;
    rig.guest.probe();
    AsDriver::File f;
    REQUIRE(rig.guest.open(f));
    // An unknown sub-device type is refused.
    AsDriver::File other;
    REQUIRE(rig.guest.open(other));
    CHECK_EQ(rig.guest.ping(other, 0, 0, as_type::kGraphics), ~0ull);
    // The first ping selects HostMemoryAllocator.
    CHECK_EQ(rig.guest.ping(f, 0, 0, as_type::kHostMemoryAllocator), 0u);

    uint64_t size = 64 * 1024, offset = 0;
    REQUIRE(rig.guest.allocate(size, offset) == 0);
    CHECK_EQ(rig.guest.ping(f, offset, size, hma_cmd::kAllocate), 0u);
    CHECK_EQ(rig.host.maps, 1);
    CHECK_EQ(rig.dev.block_count(), 1u);
    auto* p = static_cast<uint8_t*>(rig.dev.host_address(kAreaBase + offset + 100));
    REQUIRE(p != nullptr);
    CHECK(p == rig.host.blocks[offset].get() + 100);
    CHECK(rig.dev.host_address(kAreaBase + offset + size) == nullptr);
    CHECK(rig.dev.host_address(0x40000000) == nullptr);
    // Overlapping and out-of-range allocations fail.
    CHECK_EQ(rig.guest.ping(f, offset, 4096, hma_cmd::kAllocate), ~0ull);
    CHECK_EQ(rig.guest.ping(f, offset + size, 4096, hma_cmd::kAllocate), ~0ull);  // no range there
    CHECK_EQ(rig.guest.ping(f, offset + 100, 4096, hma_cmd::kAllocate), ~0ull);   // misaligned
    rig.host.fail_next = true;
    uint64_t size2 = 4096, offset2 = 0;
    REQUIRE(rig.guest.allocate(size2, offset2) == 0);
    CHECK_EQ(rig.guest.ping(f, offset2, 4096, hma_cmd::kAllocate), ~0ull);  // host refused
    // Unallocate.
    CHECK_EQ(rig.guest.ping(f, offset, 0, hma_cmd::kUnallocate), 0u);
    CHECK_EQ(rig.host.unmaps, 1);
    CHECK(rig.dev.host_address(kAreaBase + offset) == nullptr);
    CHECK_EQ(rig.guest.ping(f, offset, 0, hma_cmd::kUnallocate), ~0ull);
    CHECK_EQ(rig.guest.ping(f, 0, 0, 77), ~0ull);
    // Ping on a handle without a ping page.
    rig.guest.w(as_reg::kPing, 555);
}

TEST(releasing_frees_blocks)
{
    Rig rig;
    rig.guest.probe();
    AsDriver::File f;
    REQUIRE(rig.guest.open(f));
    rig.guest.ping(f, 0, 0, as_type::kHostMemoryAllocator);
    uint64_t size = 8192, offset = 0;
    REQUIRE(rig.guest.allocate(size, offset) == 0);
    REQUIRE(rig.guest.ping(f, offset, size, hma_cmd::kAllocate) == 0);
    // Deallocating the range drops the block inside it.
    CHECK_EQ(rig.guest.deallocate(offset), 0);
    CHECK_EQ(rig.dev.block_count(), 0u);
    REQUIRE(rig.guest.allocate(size, offset) == 0);
    REQUIRE(rig.guest.ping(f, offset, size, hma_cmd::kAllocate) == 0);
    // So does destroying the handle.
    rig.guest.release(f);
    CHECK_EQ(rig.dev.block_count(), 0u);
    CHECK_EQ(rig.host.unmaps, 2);
    // And a reset drops everything.
    AsDriver::File g2;
    REQUIRE(rig.guest.open(g2));
    rig.guest.ping(g2, 0, 0, as_type::kHostMemoryAllocator);
    REQUIRE(rig.guest.ping(g2, offset, size, hma_cmd::kAllocate) == 0);
    rig.dev.reset();
    CHECK_EQ(rig.dev.block_count(), 0u);
    CHECK_EQ(rig.dev.range_count(), 0u);
    CHECK_EQ(rig.dev.handle_count(), 0u);
    CHECK(rig.host.blocks.empty());
}

TEST(anonymous_memory)
{
    AnonymousAddressSpaceMemory m;
    CHECK(m.alignment() >= 4096);
    void* p = m.map(0, m.alignment());
    REQUIRE(p != nullptr);
    static_cast<uint8_t*>(p)[0] = 1;
    m.unmap(0, m.alignment(), p);
}

TEST(shared_slots_allocate_and_free)
{
    Rig rig;
    rig.guest.probe();
    AsDriver::File f;
    REQUIRE(rig.guest.open(f));
    // set_address_space_subdevice_type(): the first ping answers 0.
    REQUIRE(rig.guest.ping(f, 0, 0, as_type::kSharedSlotsHostMemoryAllocator) == 0);
    CHECK_EQ(rig.guest.ping(f, 0, 0, hma_cmd::kCheckIfSharedSlotsSupported), 0u);
    CHECK_EQ(rig.dev.shared_block_count(), 0u);  // nothing before the first slot

    uint64_t a = 0, a_size = 0;
    REQUIRE(rig.guest.slot_malloc(f, 5000, a, a_size));
    CHECK_EQ(a_size, 8192u);  // whole guest pages
    CHECK_EQ(a, 0u);          // the area's first range: the new shared block
    CHECK_EQ(rig.dev.shared_block_count(), 1u);
    CHECK_EQ(rig.host.maps, 1);
    REQUIRE(rig.host.blocks.count(0));
    auto* block = rig.host.blocks[0].get();
    // The guest's and the renderer's view of a slot are the block's memory.
    CHECK(rig.dev.host_address(kAreaBase + a) == block);
    CHECK(rig.dev.host_address(kAreaBase + kSharedBlock - 1) == block + kSharedBlock - 1);
    CHECK(rig.dev.host_address(kAreaBase + kSharedBlock) == nullptr);

    uint64_t b = 0, b_size = 0;
    REQUIRE(rig.guest.slot_malloc(f, 4096, b, b_size));
    CHECK_EQ(b, 8192u);  // the same block, after a
    CHECK_EQ(b_size, 4096u);
    CHECK_EQ(rig.dev.slot_count(), 2u);
    CHECK_EQ(rig.host.maps, 1);
    block[b] = 0x77;  // the guest writes its slot

    // Another handle cannot free them; unknown commands fail.
    AsDriver::File other;
    REQUIRE(rig.guest.open(other));
    REQUIRE(rig.guest.ping(other, 0, 0, as_type::kSharedSlotsHostMemoryAllocator) == 0);
    CHECK_EQ(rig.guest.slot_free(other, a), ~0ull);
    CHECK_EQ(rig.guest.ping(f, 0, 0, 77), ~0ull);
    CHECK_EQ(rig.guest.ping(f, 0, 0, hma_cmd::kAllocate), ~0ull);  // size 0
    CHECK_EQ(rig.guest.ping(f, 0, kAddressSpaceAreaSize + 1, hma_cmd::kAllocate), ~0ull);

    // Freed slots read as zero; their pages go back (discard).
    const size_t discards = rig.host.discards.size();
    CHECK_EQ(rig.guest.slot_free(f, b), 0u);
    CHECK_EQ(rig.guest.slot_free(f, b), ~0ull);
    REQUIRE(rig.host.discards.size() == discards + 1);
    CHECK(rig.host.discards.back() == std::make_pair(b, b_size));
    CHECK_EQ(block[b], uint8_t{0});
    // The hole is reused (best fit) and reads as zero again.
    uint64_t c = 0, c_size = 0;
    REQUIRE(rig.guest.slot_malloc(f, 100, c, c_size));
    CHECK_EQ(c, b);
    CHECK_EQ(block[c], uint8_t{0});
    // A slot is no allocator block: the other sub-device's unallocate and
    // DEALLOCATE_BLOCK of the shared block's range fail.
    AsDriver::File hma;
    REQUIRE(rig.guest.open(hma));
    REQUIRE(rig.guest.ping(hma, 0, 0, as_type::kHostMemoryAllocator) == 0);
    CHECK_EQ(rig.guest.ping(hma, 0, 0, hma_cmd::kUnallocate), ~0ull);
    CHECK_EQ(rig.guest.ping(hma, 0, 4096, hma_cmd::kAllocate), ~0ull);
    CHECK_EQ(rig.guest.deallocate(0), -EINVAL);
    CHECK_EQ(rig.dev.shared_block_count(), 1u);

    // Destroying the handle frees its slots; the empty block stays (one is kept).
    rig.guest.release(f);
    CHECK_EQ(rig.dev.slot_count(), 0u);
    CHECK_EQ(rig.dev.shared_block_count(), 1u);
    CHECK_EQ(rig.host.unmaps, 0);
    rig.dev.reset();
    CHECK_EQ(rig.dev.shared_block_count(), 0u);
    CHECK_EQ(rig.dev.range_count(), 0u);
    CHECK(rig.host.blocks.empty());
}

TEST(shared_blocks_grow_and_shrink)
{
    Rig rig;
    rig.guest.probe();
    AsDriver::File f;
    REQUIRE(rig.guest.open(f));
    REQUIRE(rig.guest.ping(f, 0, 0, as_type::kSharedSlotsHostMemoryAllocator) == 0);
    // A guest range first: shared blocks and guest ranges never overlap.
    uint64_t gsize = 16384, goff = 0;
    REQUIRE(rig.guest.allocate(gsize, goff) == 0);
    CHECK_EQ(goff, 0u);
    uint64_t s[4] = {}, n = 0;
    REQUIRE(rig.guest.slot_malloc(f, kSharedBlock, s[0], n));  // fills a block
    CHECK_EQ(s[0], gsize);
    REQUIRE(rig.guest.slot_malloc(f, 4096, s[1], n));  // a second block
    CHECK_EQ(s[1], gsize + kSharedBlock);
    REQUIRE(rig.guest.slot_malloc(f, 3 * kSharedBlock, s[2], n));  // larger than a block: its own
    CHECK_EQ(n, 3 * kSharedBlock);
    CHECK_EQ(rig.dev.shared_block_count(), 3u);
    uint64_t g2size = 4096, g2off = 0;
    REQUIRE(rig.guest.allocate(g2size, g2off) == 0);
    CHECK(g2off >= s[2] + 3 * kSharedBlock);  // after every shared block
    CHECK_EQ(rig.dev.range_count(), 5u);
    // Emptied blocks go, but one.
    CHECK_EQ(rig.guest.slot_free(f, s[0]), 0u);
    CHECK_EQ(rig.dev.shared_block_count(), 3u);  // the one kept
    CHECK_EQ(rig.guest.slot_free(f, s[2]), 0u);
    CHECK_EQ(rig.dev.shared_block_count(), 2u);
    CHECK_EQ(rig.host.unmaps, 1);
    CHECK_EQ(rig.guest.slot_free(f, s[1]), 0u);
    CHECK_EQ(rig.dev.shared_block_count(), 1u);
    CHECK_EQ(rig.dev.range_count(), 3u);  // two guest ranges and the kept block
    // The host refusing memory fails the allocation and leaves no range.
    rig.host.fail_next = true;
    REQUIRE(rig.guest.slot_malloc(f, 2 * kSharedBlock, s[3], n) == false);
    CHECK_EQ(rig.dev.range_count(), 3u);
}

TEST(shared_slots_in_a_full_area)
{
    FakeGuest g;
    RecordingMemory host;
    GoldfishAddressSpace dev{g.memory, host, GoldfishAddressSpace::Options{kAreaBase, 2 * kSharedBlock, 4, kSharedBlock}};
    AsDriver guest{g, dev};
    guest.probe();
    AsDriver::File f;
    REQUIRE(guest.open(f));
    REQUIRE(guest.ping(f, 0, 0, as_type::kSharedSlotsHostMemoryAllocator) == 0);
    uint64_t gsize = kSharedBlock + 4096, goff = 0;
    REQUIRE(guest.allocate(gsize, goff) == 0);
    uint64_t off = 0, n = 0;
    CHECK(!guest.slot_malloc(f, 4096, off, n));  // no room for a shared block
    CHECK_EQ(dev.shared_block_count(), 0u);
    CHECK_EQ(dev.range_count(), 1u);
}

TEST(renderer_memory)
{
    Rig rig;
    rig.guest.probe();
    alignas(4096) static uint8_t mem[4 * 4096];
    uint64_t size = 4 * 4096, offset = 0;
    // Only inside a range the guest reserved.
    CHECK(!rig.dev.map_user_memory(kAreaBase, mem, sizeof(mem)));
    REQUIRE(rig.guest.allocate(size, offset) == 0);
    CHECK(!rig.dev.map_user_memory(kAreaBase + offset + 1, mem, 4096));       // unaligned
    CHECK(!rig.dev.map_user_memory(kAreaBase + offset, mem + 1, 4096));       // unaligned host
    CHECK(!rig.dev.map_user_memory(kAreaBase + offset, mem, size + 4096));    // past the range
    CHECK(!rig.dev.map_user_memory(kAreaBase + offset, nullptr, 4096));
    rig.host.refuse_external = true;
    CHECK(!rig.dev.map_user_memory(kAreaBase + offset, mem, 4096));
    rig.host.refuse_external = false;
    REQUIRE(rig.dev.map_user_memory(kAreaBase + offset + 4096, mem, 2 * 4096));
    CHECK(rig.host.externals.count(offset + 4096));
    CHECK(rig.dev.host_address(kAreaBase + offset + 4096 + 5) == mem + 5);
    CHECK(rig.dev.host_address(kAreaBase + offset) == nullptr);
    CHECK(!rig.dev.map_user_memory(kAreaBase + offset + 2 * 4096, mem, 4096));  // overlaps
    // The allocator cannot put a block over it.
    AsDriver::File f;
    REQUIRE(rig.guest.open(f));
    REQUIRE(rig.guest.ping(f, 0, 0, as_type::kHostMemoryAllocator) == 0);
    CHECK_EQ(rig.guest.ping(f, offset + 4096, 4096, hma_cmd::kAllocate), ~0ull);
    CHECK_EQ(rig.guest.ping(f, offset + 4096, 0, hma_cmd::kUnallocate), ~0ull);  // not the allocator's
    REQUIRE(rig.guest.ping(f, offset, 4096, hma_cmd::kAllocate) == 0);            // beside it
    CHECK_EQ(rig.dev.block_count(), 2u);
    // The renderer unmaps it.
    CHECK(rig.dev.unmap_user_memory(kAreaBase + offset + 4096));
    CHECK(!rig.dev.unmap_user_memory(kAreaBase + offset + 4096));
    CHECK(!rig.dev.unmap_user_memory(kAreaBase + offset));  // an allocator block
    CHECK(rig.host.externals.empty());
    CHECK(rig.dev.host_address(kAreaBase + offset + 4096) == nullptr);
    // The guest frees the range first: the mapping goes with it, the
    // renderer's later unmap does nothing.
    REQUIRE(rig.dev.map_user_memory(kAreaBase + offset + 4096, mem, 3 * 4096));
    CHECK_EQ(rig.guest.deallocate(offset), 0);
    CHECK(rig.host.externals.empty());
    CHECK_EQ(rig.dev.block_count(), 0u);
    CHECK(!rig.dev.unmap_user_memory(kAreaBase + offset + 4096));
    // Destroying a handle leaves renderer memory alone; a reset does not.
    uint64_t size2 = 4096, offset2 = 0;
    REQUIRE(rig.guest.allocate(size2, offset2) == 0);
    REQUIRE(rig.dev.map_user_memory(kAreaBase + offset2, mem, 4096));
    rig.guest.release(f);
    CHECK_EQ(rig.dev.block_count(), 1u);
    rig.dev.reset();
    CHECK(rig.host.externals.empty());
    CHECK_EQ(rig.host.external_unmaps, 3);
}

// The runtime's area memory: one host mapping, a block at arena + offset, so
// adjacent blocks are adjacent host memory (runtime DeviceMemory).
class ArenaMemory final : public AddressSpaceMemory {
public:
    explicit ArenaMemory(uint64_t size) : arena(size) {}
    void* map(uint64_t offset, uint64_t size) override
    {
        std::memset(arena.data() + offset, 0, size);
        return arena.data() + offset;
    }
    void unmap(uint64_t, uint64_t, void*) override {}
    uint64_t alignment() const override { return 4096; }
    bool map_external(uint64_t, void*, uint64_t) override { return true; }
    std::vector<uint8_t> arena;
};

// host_range() bounds an access by the one allocation that backs it: never
// across two blocks, even where their host memory is adjacent, never into a
// shared block's free space or the next slot.
TEST(host_range_bounds)
{
    constexpr uint64_t kArea = 1u << 20;
    FakeGuest g;
    ArenaMemory host(kArea);
    GoldfishAddressSpace dev{g.memory, host, GoldfishAddressSpace::Options{kAreaBase, kArea, 4, kSharedBlock}};
    AsDriver guest{g, dev};
    guest.probe();
    AsDriver::File f;
    REQUIRE(guest.open(f));
    REQUIRE(guest.ping(f, 0, 0, as_type::kHostMemoryAllocator) == 0);
    // Two allocator blocks in two adjacent ranges.
    uint64_t s1 = 8192, o1 = 0, s2 = 8192, o2 = 0;
    REQUIRE(guest.allocate(s1, o1) == 0);
    REQUIRE(guest.allocate(s2, o2) == 0);
    REQUIRE(o2 == o1 + s1);
    REQUIRE(guest.ping(f, o1, s1, hma_cmd::kAllocate) == 0);
    REQUIRE(guest.ping(f, o2, s2, hma_cmd::kAllocate) == 0);
    uint8_t* arena = host.arena.data();
    CHECK(dev.host_range(kAreaBase + o1, s1) == arena + o1);
    CHECK(dev.host_range(kAreaBase + o1 + 100, s1 - 100) == arena + o1 + 100);
    CHECK(dev.host_range(kAreaBase + o2 + s2 - 1, 1) == arena + o2 + s2 - 1);
    // Both ends are backed and the host memory is contiguous: still refused.
    CHECK(dev.host_address(kAreaBase + o1) == arena + o1);
    CHECK(dev.host_address(kAreaBase + o2 + s2 - 1) == arena + o2 + s2 - 1);
    CHECK(dev.host_range(kAreaBase + o1, s1 + 1) == nullptr);
    CHECK(dev.host_range(kAreaBase + o1, s1 + s2) == nullptr);
    CHECK(dev.host_range(kAreaBase + o1 + s1 - 4, 8) == nullptr);
    CHECK(dev.host_range(kAreaBase + o1, 0) == nullptr);
    CHECK(dev.host_range(kAreaBase + o1, ~0ull) == nullptr);
    CHECK(dev.host_range(kAreaBase + o2 + s2, 1) == nullptr);  // past the last block
    CHECK(dev.host_range(kAreaBase - 1, 2) == nullptr);
    CHECK(dev.host_range(0, 1) == nullptr);
    // A reserved range without host memory.
    uint64_t s3 = 4096, o3 = 0;
    REQUIRE(guest.allocate(s3, o3) == 0);
    CHECK(dev.host_range(kAreaBase + o3, 1) == nullptr);
    // Renderer memory: bounded by its own size.
    alignas(4096) static uint8_t mem[4096];
    REQUIRE(dev.map_user_memory(kAreaBase + o3, mem, sizeof(mem)));
    CHECK(dev.host_range(kAreaBase + o3 + 16, sizeof(mem) - 16) == mem + 16);
    CHECK(dev.host_range(kAreaBase + o3 + 16, sizeof(mem) - 15) == nullptr);

    // Shared slots: one slot, never the next one or the free space.
    AsDriver::File sf;
    REQUIRE(guest.open(sf));
    REQUIRE(guest.ping(sf, 0, 0, as_type::kSharedSlotsHostMemoryAllocator) == 0);
    uint64_t a = 0, an = 0, b = 0, bn = 0;
    REQUIRE(guest.slot_malloc(sf, 4096, a, an));
    REQUIRE(guest.slot_malloc(sf, 8192, b, bn));
    REQUIRE(b == a + an);
    CHECK(dev.host_range(kAreaBase + a, an) == arena + a);
    CHECK(dev.host_range(kAreaBase + b, bn) == arena + b);
    CHECK(dev.host_range(kAreaBase + a, an + 1) == nullptr);
    CHECK(dev.host_range(kAreaBase + b + bn - 1, 1) == arena + b + bn - 1);
    CHECK(dev.host_range(kAreaBase + b + bn, 1) == nullptr);  // the block's free space
    CHECK(dev.host_address(kAreaBase + b + bn) != nullptr);   // which host_address still maps
    CHECK_EQ(guest.slot_free(sf, a), 0u);
    CHECK(dev.host_range(kAreaBase + a, 1) == nullptr);
    CHECK(dev.host_range(kAreaBase + b, bn) == arena + b);
}

// ---- the Media sub-device ----

namespace {

// Records each request, writes its metadata to the block's first word and
// can hold one ping until released.
class FakeMediaHost final : public AddressSpaceMediaHost {
public:
    struct Ping {
        uint64_t client;
        uint64_t metadata;
        uint8_t* block;
        uint64_t size;
    };
    void ping(uint64_t client, uint64_t metadata, uint8_t* block, uint64_t size) override
    {
        std::unique_lock lock(mu);
        pings.push_back(Ping{client, metadata, block, size});
        std::memcpy(block + (((metadata >> 8) & 0xff) << 20), &metadata, sizeof(metadata));
        if (hold) {
            held = true;
            cv.notify_all();
            cv.wait_for(lock, std::chrono::seconds(10), [&] { return !hold; });
            held = false;
        }
    }
    void close(uint64_t client) override
    {
        std::lock_guard lock(mu);
        closes.push_back(client);
    }
    bool wait_held()
    {
        std::unique_lock lock(mu);
        return cv.wait_for(lock, std::chrono::seconds(10), [&] { return held; });
    }
    void release()
    {
        std::lock_guard lock(mu);
        hold = false;
        cv.notify_all();
    }
    size_t ping_count()
    {
        std::lock_guard lock(mu);
        return pings.size();
    }
    std::vector<uint64_t> close_list()
    {
        std::lock_guard lock(mu);
        return closes;
    }
    uint64_t last_client()
    {
        std::lock_guard lock(mu);
        return pings.empty() ? 0 : pings.back().client;
    }

    std::mutex mu;
    std::condition_variable cv;
    std::vector<Ping> pings;
    std::vector<uint64_t> closes;
    bool hold = false;
    bool held = false;
};

// GoldfishMediaTransportImpl's open: a handle, a block of kMediaBlockSize,
// the selecting ping at the block's offset. Returns the block's area offset.
bool open_media(Rig& rig, AsDriver::File& f, uint64_t& offset)
{
    if (!rig.guest.open(f)) return false;
    uint64_t size = kMediaBlockSize;
    if (rig.guest.allocate(size, offset) != 0) return false;
    return rig.guest.ping(f, offset, 0x5a5a5a5a, as_type::kMedia) == 0;
}

// sendOperation(): metadata = type << 56 | slot << 8 | op, at the block.
uint64_t media_metadata(uint64_t type, uint64_t slot, uint64_t op) { return type << 56 | slot << 8 | op; }

}  // namespace

TEST(media_needs_a_host)
{
    Rig rig;
    rig.guest.probe();
    AsDriver::File f;
    uint64_t offset = 0;
    CHECK(!open_media(rig, f, offset));
    CHECK_EQ(rig.dev.media_block_count(), 0u);
    CHECK_EQ(rig.host.maps, 0);
}

TEST(media_block_and_requests)
{
    Rig rig;
    FakeMediaHost media;
    rig.dev.set_media_host(&media);
    rig.guest.probe();
    AsDriver::File f;
    uint64_t offset = 0;
    REQUIRE(open_media(rig, f, offset));
    CHECK_EQ(rig.dev.media_block_count(), 1u);
    CHECK_EQ(media.ping_count(), 0u);  // the selection is not a request
    auto* block = static_cast<uint8_t*>(rig.dev.host_address(kAreaBase + offset));
    REQUIRE(block != nullptr);
    // The guest's view of the block is the host's.
    CHECK(rig.dev.host_range(kAreaBase + offset, kMediaBlockSize) == block);

    const uint64_t md = media_metadata(2, 16, 2);  // H.264, slot 16, DecodeImage
    CHECK_EQ(rig.guest.ping(f, offset, 0, md), md);  // metadata comes back unchanged
    REQUIRE(media.ping_count() == 1u);
    CHECK_EQ(media.pings[0].client, 1u);  // the device's first client
    CHECK_EQ(media.pings[0].metadata, md);
    CHECK(media.pings[0].block == block);
    CHECK(media.pings[0].size >= kMediaBlockSize);
    uint64_t seen = 0;
    std::memcpy(&seen, block + (uint64_t{16} << 20), sizeof(seen));
    CHECK_EQ(seen, md);

    // A second process gets a block of its own.
    AsDriver::File g2;
    uint64_t offset2 = 0;
    REQUIRE(open_media(rig, g2, offset2));
    CHECK(offset2 != offset);
    CHECK_EQ(rig.dev.media_block_count(), 2u);
    rig.guest.ping(g2, offset2, 0, media_metadata(3, 0, 0));
    REQUIRE(media.ping_count() == 2u);
    CHECK(media.pings[1].block == rig.dev.host_address(kAreaBase + offset2));
    CHECK_EQ(media.pings[1].client, 2u);

    // DESTROY_HANDLE: the host closes the client, then its block goes.
    const int unmaps = rig.host.unmaps;
    rig.guest.release(f);
    CHECK(media.close_list() == std::vector<uint64_t>{1});
    CHECK_EQ(rig.dev.media_block_count(), 1u);
    CHECK_EQ(rig.host.unmaps, unmaps + 1);
    CHECK(rig.dev.host_address(kAreaBase + offset) == nullptr);
    rig.dev.set_media_host(nullptr);
}

TEST(media_selection_bounds)
{
    Rig rig;
    FakeMediaHost media;
    rig.dev.set_media_host(&media);
    rig.guest.probe();
    AsDriver::File f;
    REQUIRE(rig.guest.open(f));
    // No range reserved there.
    CHECK_EQ(rig.guest.ping(f, 0x100000, 0, as_type::kMedia), ~0ull);
    // A range too small for the block.
    uint64_t size = 4096, offset = 0;
    REQUIRE(rig.guest.allocate(size, offset) == 0);
    CHECK_EQ(rig.guest.ping(f, offset, 0, as_type::kMedia), ~0ull);
    CHECK_EQ(rig.dev.media_block_count(), 0u);
    // Not inside the range's start (unaligned).
    uint64_t big = kMediaBlockSize + 8192, boff = 0;
    REQUIRE(rig.guest.allocate(big, boff) == 0);
    CHECK_EQ(rig.guest.ping(f, boff + 100, 0, as_type::kMedia), ~0ull);
    // A failed selection selects nothing: the next ping can still select.
    CHECK_EQ(rig.guest.ping(f, boff, 0, as_type::kMedia), 0u);
    CHECK_EQ(rig.dev.media_block_count(), 1u);
    // A request without its block (the range freed) reaches no host.
    REQUIRE(rig.guest.deallocate(boff) == 0);
    CHECK(media.close_list() == std::vector<uint64_t>{1});  // failed selections make no client
    CHECK_EQ(rig.dev.media_block_count(), 0u);
    rig.guest.ping(f, boff, 0, media_metadata(2, 0, 2));
    CHECK_EQ(media.ping_count(), 0u);
    // ...and closing the handle closes nothing twice.
    rig.guest.release(f);
    CHECK_EQ(media.close_list().size(), 1u);
    rig.dev.set_media_host(nullptr);
}

TEST(media_release_during_a_ping)
{
    Rig rig;
    FakeMediaHost media;
    rig.dev.set_media_host(&media);
    rig.guest.probe();
    AsDriver::File f;
    uint64_t offset = 0;
    REQUIRE(open_media(rig, f, offset));
    media.hold = true;
    std::thread vcpu([&] { rig.guest.ping(f, offset, 0, media_metadata(2, 0, 3)); });
    REQUIRE(media.wait_held());
    // Another vCPU frees the range and the handle while the ping runs:
    // the block stays mapped and the handle open until the ping returns.
    const int unmaps = rig.host.unmaps;
    CHECK_EQ(rig.guest.deallocate(offset), 0);
    rig.guest.release(f);
    CHECK_EQ(rig.host.unmaps, unmaps);
    CHECK(media.close_list().empty());
    CHECK_EQ(rig.dev.media_block_count(), 1u);
    media.release();
    vcpu.join();
    CHECK_EQ(rig.host.unmaps, unmaps + 1);
    CHECK(media.close_list() == std::vector<uint64_t>{1});
    CHECK_EQ(rig.dev.media_block_count(), 0u);
    rig.dev.set_media_host(nullptr);
}

TEST(media_reset_and_detach)
{
    Rig rig;
    FakeMediaHost media;
    rig.dev.set_media_host(&media);
    rig.guest.probe();
    AsDriver::File a, b;
    uint64_t oa = 0, ob = 0;
    REQUIRE(open_media(rig, a, oa));
    REQUIRE(open_media(rig, b, ob));
    rig.dev.reset();
    auto closes = media.close_list();
    CHECK_EQ(closes.size(), 2u);
    CHECK_EQ(rig.dev.media_block_count(), 0u);
    CHECK_EQ(rig.dev.block_count(), 0u);
    // After a detach the device calls the host no more.
    rig.guest.probe();
    AsDriver::File c;
    uint64_t oc = 0;
    REQUIRE(open_media(rig, c, oc));
    rig.dev.set_media_host(nullptr);
    rig.guest.ping(c, oc, 0, media_metadata(2, 0, 2));
    rig.guest.release(c);
    CHECK_EQ(media.ping_count(), 0u);
    CHECK_EQ(media.close_list().size(), 2u);
    CHECK_EQ(rig.dev.media_block_count(), 0u);
    // A new handle cannot select it.
    AsDriver::File d;
    uint64_t od = 0;
    CHECK(!open_media(rig, d, od));
}

// A reset while a ping runs, then a new guest whose handle has the old
// one's number: the new handle's block is a client of its own, the old
// ping's return frees only the old block, each block is freed and closed
// once
TEST(media_reset_during_a_ping_then_the_handle_reused)
{
    Rig rig;
    FakeMediaHost media;
    rig.dev.set_media_host(&media);
    rig.guest.probe();
    AsDriver::File f;
    uint64_t offset = 0;
    REQUIRE(open_media(rig, f, offset));
    media.hold = true;
    std::thread vcpu([&] { rig.guest.ping(f, offset, 0, media_metadata(2, 0, 3)); });
    REQUIRE(media.wait_held());
    rig.dev.reset();
    CHECK_EQ(rig.dev.media_block_count(), 1u);  // the ping still uses it
    CHECK(media.close_list().empty());
    // the new guest: the same handle number, a block of its own
    rig.guest.probe();
    AsDriver::File g;
    uint64_t og = 0;
    REQUIRE(open_media(rig, g, og));
    std::printf("old handle %u, new handle %u\n", f.handle, g.handle);
    CHECK_EQ(g.handle, f.handle);
    CHECK(og != offset);  // the old block keeps its area until its ping returns
    CHECK_EQ(rig.dev.media_block_count(), 2u);
    CHECK_EQ(rig.dev.range_count(), 2u);  // the new guest's range and the old block's hold
    media.release();
    vcpu.join();
    // the old block went with its ping, its area free again; the new one stays
    CHECK_EQ(rig.dev.media_block_count(), 1u);
    CHECK_EQ(rig.dev.range_count(), 1u);
    CHECK(media.close_list() == std::vector<uint64_t>{1});
    rig.guest.ping(g, og, 0, media_metadata(2, 0, 2));
    CHECK_EQ(media.last_client(), 2u);
    rig.guest.release(g);
    CHECK_EQ(rig.dev.media_block_count(), 0u);
    CHECK((media.close_list() == std::vector<uint64_t>{1, 2}));
    CHECK_EQ(rig.dev.block_count(), 0u);
    rig.dev.set_media_host(nullptr);
}

// A detach that finds a call still running after its 2 s says so (the
// caller keeps the host alive); once the call returns the device calls the
// host no more
TEST(media_detach_reports_a_call_that_still_runs)
{
    Rig rig;
    FakeMediaHost media;
    CHECK(rig.dev.set_media_host(&media));
    rig.guest.probe();
    AsDriver::File f;
    uint64_t offset = 0;
    REQUIRE(open_media(rig, f, offset));
    media.hold = true;
    std::thread vcpu([&] { rig.guest.ping(f, offset, 0, media_metadata(2, 0, 3)); });
    REQUIRE(media.wait_held());
    const auto t0 = std::chrono::steady_clock::now();
    CHECK(!rig.dev.set_media_host(nullptr));
    const auto waited = std::chrono::steady_clock::now() - t0;
    CHECK(waited >= std::chrono::milliseconds(1900) && waited < std::chrono::seconds(5));
    media.release();
    vcpu.join();
    rig.guest.ping(f, offset, 0, media_metadata(2, 0, 2));
    rig.guest.release(f);
    CHECK_EQ(media.ping_count(), 1u);
    CHECK(media.close_list().empty());
    CHECK(rig.dev.set_media_host(nullptr));  // already detached
}
