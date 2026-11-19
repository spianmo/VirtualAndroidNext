// SPDX-License-Identifier: GPL-2.0-or-later
#include <cerrno>
#include <map>
#include <memory>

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

    std::map<uint64_t, std::unique_ptr<uint8_t[]>> blocks;
    int maps = 0;
    int unmaps = 0;
    bool fail_next = false;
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
    // adds the area base. Returns metadata.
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
};

struct Rig {
    FakeGuest g;
    RecordingMemory host;
    GoldfishAddressSpace dev{g.memory, host, GoldfishAddressSpace::Options{kAreaBase, kAddressSpaceAreaSize, 4}};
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
