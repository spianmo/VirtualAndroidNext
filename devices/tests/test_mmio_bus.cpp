// SPDX-License-Identifier: GPL-2.0-or-later
#include "check.h"
#include "van/devices/mmio.h"

using namespace van::devices;

namespace {

struct Recorder final : MmioDevice {
    uint64_t last_offset = ~0ull;
    unsigned last_size = 0;
    uint64_t last_value = 0;
    unsigned reads = 0;
    unsigned writes = 0;
    bool saw_dispatch = false;

    uint64_t mmio_read(uint64_t offset, unsigned size) override
    {
        reads++;
        last_offset = offset;
        last_size = size;
        saw_dispatch = in_mmio_dispatch();
        return 0x1122334455667788ull;
    }
    void mmio_write(uint64_t offset, unsigned size, uint64_t value) override
    {
        writes++;
        last_offset = offset;
        last_size = size;
        last_value = value;
    }
};

}  // namespace

TEST(add_rejects_overlaps_and_bad_windows)
{
    MmioBus bus;
    Recorder a, b;
    CHECK(bus.add(0x1000, 0x100, a, "a"));
    CHECK(!bus.add(0x1000, 0x100, b, "same"));
    CHECK(!bus.add(0x10ff, 0x10, b, "tail"));
    CHECK(!bus.add(0x0f80, 0x81, b, "head"));
    CHECK(!bus.add(0x0f00, 0x400, b, "cover"));
    CHECK(bus.add(0x1100, 0x100, b, "adjacent above"));
    CHECK(bus.add(0x0f00, 0x100, b, "adjacent below"));
    CHECK(!bus.add(0x5000, 0, b, "empty"));
    CHECK(!bus.add(~0ull - 0x10, 0x100, b, "wraps"));
    bus.seal();
    CHECK(!bus.add(0x9000, 0x100, b, "after seal"));
    CHECK_EQ(bus.regions().size(), 3u);
    CHECK_EQ(bus.regions()[0].base, 0x0f00u);
}

TEST(map_and_dispatch_with_offsets)
{
    MmioBus bus;
    Recorder dev;
    REQUIRE(bus.add(0xa003600, 0x200, dev, "virtio"));
    bus.seal();
    CHECK(!bus.map(0xa0035ff, 4));
    CHECK(!bus.map(0xa003600, 0x201));
    CHECK(!bus.map(0xa003600, 0));
    auto whole = bus.map(0xa003600, 0x200);
    REQUIRE(whole.has_value());
    CHECK_EQ(whole->offset, 0u);
    auto part = bus.map(0xa003700, 0x100);
    REQUIRE(part.has_value());
    CHECK_EQ(part->offset, 0x100u);
    CHECK_EQ(part->region, whole->region);

    CHECK_EQ(bus.read(*part, 0x10, 4), 0x55667788u);
    CHECK_EQ(dev.last_offset, 0x110u);
    CHECK_EQ(dev.last_size, 4u);
    CHECK(dev.saw_dispatch);
    CHECK(!in_mmio_dispatch());
    CHECK_EQ(bus.read(*whole, 0, 1), 0x88u);
    CHECK_EQ(bus.read(*whole, 0, 2), 0x7788u);
    CHECK_EQ(bus.read(*whole, 0, 8), 0x1122334455667788ull);

    bus.write(*whole, 0x70, 2, 0xabcdef);
    CHECK_EQ(dev.last_offset, 0x70u);
    CHECK_EQ(dev.last_size, 2u);
    CHECK_EQ(dev.last_value, 0xcdefu);  // truncated to the access size
}

TEST(bad_accesses_read_all_ones_and_drop_writes)
{
    MmioBus bus;
    Recorder dev;
    REQUIRE(bus.add(0x9010000, 0x1000, dev, "rtc"));
    bus.seal();
    auto h = bus.map(0x9010000, 0x1000);
    REQUIRE(h.has_value());
    CHECK_EQ(bus.read(*h, 0xffe, 4), 0xffffffffu);  // crosses the end
    CHECK_EQ(bus.read(*h, 0, 3), ~0ull);            // invalid size
    CHECK_EQ(bus.read(MmioHandle{}, 0, 4), 0xffffffffu);
    bus.write(*h, 0x1000, 4, 1);
    bus.write(*h, 0, 16, 1);
    CHECK_EQ(dev.reads, 0u);
    CHECK_EQ(dev.writes, 0u);
    CHECK(!bus.read_phys(0x9011000, 4));
    CHECK(bus.read_phys(0x9010ffc, 4).has_value());
    CHECK(!bus.write_phys(0x9010000, 5, 0));
    CHECK(bus.write_phys(0x9010008, 4, 7));
    CHECK_EQ(dev.last_offset, 8u);
}

TEST(find_returns_containing_region)
{
    MmioBus bus;
    Recorder a, b;
    REQUIRE(bus.add(0x100, 0x10, a, "a"));
    REQUIRE(bus.add(0x200, 0x10, b, "b"));
    CHECK(bus.find(0xff) == nullptr);
    CHECK(bus.find(0x100)->device == &a);
    CHECK(bus.find(0x10f)->device == &a);
    CHECK(bus.find(0x110) == nullptr);
    CHECK(bus.find(0x205)->device == &b);
    CHECK_STR(bus.find(0x205)->name, "b");
}
