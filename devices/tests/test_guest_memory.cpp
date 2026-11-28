// SPDX-License-Identifier: GPL-2.0-or-later
#include <vector>

#include "check.h"
#include "van/devices/guest_memory.h"

using namespace van::devices;

TEST(regions_must_not_overlap)
{
    std::vector<uint8_t> a(0x1000), b(0x1000);
    GuestMemory m;
    CHECK(m.add_region(0x1000, 0x1000, a.data()));
    CHECK(!m.add_region(0x1800, 0x1000, b.data()));
    CHECK(!m.add_region(0x0800, 0x1000, b.data()));
    CHECK(!m.add_region(0x3000, 0, b.data()));
    CHECK(!m.add_region(0x3000, 0x10, nullptr));
    CHECK(!m.add_region(~0ull - 0x10, 0x100, b.data()));
    CHECK(m.add_region(0x2000, 0x1000, b.data()));
    CHECK_EQ(m.regions().size(), 2u);
    CHECK(m.remove_region(0x1000));
    CHECK(!m.remove_region(0x1000));
    CHECK_EQ(m.regions().size(), 1u);
}

TEST(host_pointer_bounds)
{
    std::vector<uint8_t> ram(0x1000);
    GuestMemory m;
    REQUIRE(m.add_region(0x40000000, 0x1000, ram.data()));
    CHECK(m.host_pointer(0x40000000, 0x1000, true) == ram.data());
    CHECK(m.host_pointer(0x40000ff0, 0x10, false) == ram.data() + 0xff0);
    CHECK(m.host_pointer(0x40000ff0, 0x11, false) == nullptr);
    CHECK(m.host_pointer(0x3fffffff, 1, false) == nullptr);
    CHECK(m.host_pointer(0x40001000, 0, false) == nullptr);
}

TEST(accesses_split_across_adjacent_regions_and_fail_on_holes)
{
    std::vector<uint8_t> a(0x100, 0), b(0x100, 0), c(0x100, 0);
    GuestMemory m;
    REQUIRE(m.add_region(0x1000, 0x100, a.data()));
    REQUIRE(m.add_region(0x1100, 0x100, b.data()));  // adjacent, other host buffer
    REQUIRE(m.add_region(0x1300, 0x100, c.data()));  // after a hole
    uint8_t src[0x20];
    for (int i = 0; i < 0x20; i++) src[i] = static_cast<uint8_t>(i + 1);
    CHECK(m.write(0x10f0, src, sizeof(src)));
    CHECK_EQ(a[0xf0], 1u);
    CHECK_EQ(a[0xff], 0x10u);
    CHECK_EQ(b[0x00], 0x11u);
    CHECK_EQ(b[0x0f], 0x20u);
    uint8_t dst[0x20] = {};
    CHECK(m.read(0x10f0, dst, sizeof(dst)));
    CHECK(std::memcmp(src, dst, sizeof(src)) == 0);

    std::vector<HostRange> ranges;
    CHECK(m.host_ranges(0x10f0, 0x20, true, ranges));
    REQUIRE(ranges.size() == 2);
    CHECK(ranges[0].data == a.data() + 0xf0);
    CHECK_EQ(ranges[0].size, 0x10u);
    CHECK(ranges[1].data == b.data());

    // Crossing into the hole fails and touches nothing.
    std::memset(b.data(), 0, b.size());
    CHECK(!m.write(0x11f0, src, sizeof(src)));
    CHECK_EQ(b[0xf0], 0u);
    ranges.clear();
    CHECK(!m.host_ranges(0x11f0, 0x20, false, ranges));
    CHECK(ranges.empty());
    CHECK(!m.read(0x1200, dst, 1));
    CHECK(m.fill(0x1300, 0xaa, 0x100));
    CHECK_EQ(c[0xff], 0xaau);
}

TEST(read_only_regions)
{
    std::vector<uint8_t> rom(0x100, 0x5a);
    GuestMemory m;
    REQUIRE(m.add_region(0x0, 0x100, rom.data(), GuestMemory::Access::ReadOnly, "rom"));
    uint32_t v = 0;
    CHECK(m.load(0x10, v));
    CHECK_EQ(v, 0x5a5a5a5au);
    CHECK(!m.store<uint32_t>(0x10, 1));
    CHECK(m.host_pointer(0x10, 4, true) == nullptr);
    CHECK(m.host_pointer(0x10, 4, false) != nullptr);
    CHECK_STR(m.regions()[0].name, "rom");
}

TEST(host_buffers_merge_contiguous_host_memory)
{
    std::vector<uint8_t> a(0x3000), b(0x1000), rom(0x1000);
    GuestMemory m;
    REQUIRE(m.add_region(0x10000, 0x3000, a.data()));
    REQUIRE(m.add_region(0x13000, 0x1000, b.data()));  // adjacent in the guest, other host buffer
    REQUIRE(m.add_region(0x20000, 0x1000, rom.data(), GuestMemory::Access::ReadOnly, "rom"));

    // contiguous pages of one region become one range; a gap starts another
    const uint64_t gpas[] = {0x10000, 0x11000, 0x12000, 0x12800, 0x10000};
    const uint32_t sizes[] = {0x1000, 0x1000, 0x800, 0x100, 0x10};
    std::vector<HostRange> out;
    CHECK_EQ(m.host_buffers(gpas, sizes, 5, true, out), 5u);
    REQUIRE(out.size() == 2);
    CHECK(out[0].data == a.data());
    CHECK_EQ(out[0].size, 0x2900u);
    CHECK(out[1].data == a.data());
    CHECK_EQ(out[1].size, 0x10u);

    // guest-contiguous across two host buffers: two ranges
    const uint64_t across[] = {0x12000, 0x13000};
    const uint32_t pages[] = {0x1000, 0x1000};
    out.clear();
    CHECK_EQ(m.host_buffers(across, pages, 2, false, out), 2u);
    REQUIRE(out.size() == 2 || (out.size() == 1 && a.data() + a.size() == b.data()));
    if (out.size() == 2) CHECK(out[1].data == b.data());

    // the first buffer that fails is reported and nothing is appended
    out.assign(1, HostRange{nullptr, 7});
    const uint64_t bad_tail[] = {0x10000, 0x12800};
    const uint32_t bad_sizes[] = {0x100, 0x1000};  // past the region's end
    CHECK_EQ(m.host_buffers(bad_tail, bad_sizes, 2, false, out), 1u);
    CHECK(out.size() == 1 && out[0].size == 7);
    const uint64_t hole[] = {0x10000, 0x18000};
    CHECK_EQ(m.host_buffers(hole, pages, 2, false, out), 1u);
    const uint32_t empty[] = {0x10, 0};
    CHECK_EQ(m.host_buffers(gpas, empty, 2, false, out), 1u);
    const uint64_t in_rom[] = {0x10000, 0x20000};
    CHECK_EQ(m.host_buffers(in_rom, pages, 2, true, out), 1u);
    CHECK(out.size() == 1);
    CHECK_EQ(m.host_buffers(in_rom, pages, 2, false, out), 2u);
    CHECK(out.size() == 3 && out[2].data == rom.data());
    CHECK_EQ(m.host_buffers(gpas, sizes, 0, false, out), 0u);
}
