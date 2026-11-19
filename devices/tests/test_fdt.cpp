// SPDX-License-Identifier: GPL-2.0-or-later
#include "check.h"
#include "van/devices/fdt.h"

using namespace van::devices;

namespace {

uint32_t be32(const std::vector<uint8_t>& b, size_t off)
{
    return (uint32_t{b[off]} << 24) | (uint32_t{b[off + 1]} << 16) | (uint32_t{b[off + 2]} << 8) | b[off + 3];
}

Fdt sample()
{
    Fdt fdt;
    fdt.root().set_u32("#address-cells", 2);
    fdt.root().set_u32("#size-cells", 2);
    fdt.root().set_string("compatible", "linux,ranchu");
    FdtNode& a = fdt.root().add_child("virtio_mmio@a003600");
    a.set_empty("dma-coherent");
    a.set_cells("reg", {0, 0xa003600, 0, 0x200});
    a.set_strings("compatible", {"google,goldfish-sync", "generic,goldfish-sync"});
    fdt.root().add_child("chosen").set_string("bootargs", "console=hvc0");
    fdt.root().add_child("firmware").add_child("android").set_string("hardware", "ranchu");
    fdt.root().add_child("memory@40000000").set_u64("reg64", 0x100000000ull);
    fdt.reservations.push_back(FdtReservation{0x48000000, 0x1000});
    return fdt;
}

}  // namespace

TEST(header_is_version_17)
{
    const std::vector<uint8_t> blob = sample().serialize();
    REQUIRE(blob.size() >= 40);
    CHECK_EQ(be32(blob, 0), Fdt::kMagic);
    CHECK_EQ(be32(blob, 4), blob.size());
    CHECK_EQ(be32(blob, 20), 17u);
    CHECK_EQ(be32(blob, 24), 16u);
    CHECK_EQ(be32(blob, 16) % 8, 0u);  // mem_rsvmap aligned
    CHECK_EQ(be32(blob, 8) % 4, 0u);   // structure block aligned
    CHECK_EQ(blob.size() % 4, 0u);
    // size_dt_struct ends with FDT_END.
    const uint32_t off_struct = be32(blob, 8);
    const uint32_t size_struct = be32(blob, 36);
    CHECK_EQ(be32(blob, off_struct), 1u);  // FDT_BEGIN_NODE
    CHECK_EQ(be32(blob, off_struct + size_struct - 4), 9u);
}

TEST(round_trip_preserves_everything_in_order)
{
    const Fdt in = sample();
    const std::vector<uint8_t> blob = in.serialize();
    std::string error;
    auto out = Fdt::parse(blob, &error);
    REQUIRE(out.has_value());
    CHECK_EQ(out->reservations.size(), 1u);
    CHECK_EQ(out->reservations[0].address, 0x48000000u);
    const auto& kids = out->root().children();
    REQUIRE(kids.size() == 4);
    CHECK_STR(kids[0]->name(), "virtio_mmio@a003600");
    CHECK_STR(std::string(kids[0]->base_name()), "virtio_mmio");
    CHECK_STR(kids[1]->name(), "chosen");
    CHECK_STR(kids[3]->name(), "memory@40000000");
    const FdtNode* v = out->find("/virtio_mmio@a003600");
    REQUIRE(v != nullptr);
    REQUIRE(v->prop("dma-coherent") != nullptr);
    CHECK(v->prop("dma-coherent")->value.empty());
    auto reg = v->prop("reg")->cells();
    REQUIRE(reg.has_value());
    CHECK_EQ((*reg)[1], 0xa003600u);
    auto compat = v->prop("compatible")->strings();
    REQUIRE(compat.has_value());
    REQUIRE(compat->size() == 2);
    CHECK_STR((*compat)[1], "generic,goldfish-sync");
    CHECK_STR(*out->find("/firmware/android")->prop("hardware")->string(), "ranchu");
    CHECK_EQ(*out->find("/memory@40000000")->prop("reg64")->u64(), 0x100000000ull);
    CHECK_EQ(*out->root().prop("#size-cells")->u32(), 2u);
    CHECK(out->find("/nope") == nullptr);
    CHECK(out->find("firmware") == nullptr);
    // Serializing the parsed tree gives the same blob.
    CHECK(out->serialize() == blob);
}

TEST(set_replaces_in_place)
{
    FdtNode n("x");
    n.set_u32("a", 1);
    n.set_u32("b", 2);
    n.set_u32("a", 3);
    REQUIRE(n.props().size() == 2);
    CHECK_STR(n.props()[0].name, "a");
    CHECK_EQ(*n.props()[0].u32(), 3u);
}

TEST(strings_table_is_deduplicated)
{
    Fdt fdt;
    for (int i = 0; i < 10; i++) {
        fdt.root().add_child("n@" + std::to_string(i)).set_string("compatible", "x");
    }
    const std::vector<uint8_t> blob = fdt.serialize();
    CHECK_EQ(be32(blob, 32), std::string("compatible").size() + 1);
}

TEST(parser_rejects_malformed_blobs)
{
    const std::vector<uint8_t> good = sample().serialize();
    std::string error;
    CHECK(!Fdt::parse(std::vector<uint8_t>(good.begin(), good.begin() + 20), &error));
    auto bad = good;
    bad[0] ^= 1;  // magic
    CHECK(!Fdt::parse(bad, &error));
    CHECK_STR(error, "bad magic");
    bad = good;
    bad[7] += 4;  // totalsize beyond the buffer
    CHECK(!Fdt::parse(bad, &error));
    bad = good;
    bad[23] = 1;  // version 1
    CHECK(!Fdt::parse(bad, &error));
    bad = good;
    // Corrupt the string offset of the first property.
    const uint32_t off_struct = be32(good, 8);
    bad[off_struct + 8 + 8 + 3] = 0xff;
    bad[off_struct + 8 + 8 + 2] = 0xff;
    CHECK(!Fdt::parse(bad, &error));
    bad = good;
    // Drop FDT_END.
    const uint32_t size_struct = be32(good, 36);
    bad[off_struct + size_struct - 1] = 4;  // NOP instead of END
    CHECK(!Fdt::parse(bad, &error));
    // Truncate the blob inside the strings block.
    bad = good;
    CHECK(!Fdt::parse(std::vector<uint8_t>(bad.begin(), bad.end() - 8), &error));
}

namespace {

void set_be32(std::vector<uint8_t>& b, size_t off, uint32_t v)
{
    b[off] = static_cast<uint8_t>(v >> 24);
    b[off + 1] = static_cast<uint8_t>(v >> 16);
    b[off + 2] = static_cast<uint8_t>(v >> 8);
    b[off + 3] = static_cast<uint8_t>(v);
}

// What `dtc -V 16` writes for the same tree: version 16, a 36-byte header
// (no size_dt_struct) and padding up to the 8-aligned reservation map.
std::vector<uint8_t> as_version_16(std::vector<uint8_t> blob)
{
    set_be32(blob, 20, 16);
    set_be32(blob, 36, 0);
    return blob;
}

}  // namespace

TEST(version_16_blobs_parse)
{
    const Fdt in = sample();
    const std::vector<uint8_t> v17 = in.serialize();
    const std::vector<uint8_t> v16 = as_version_16(v17);
    std::string error;
    auto out = Fdt::parse(v16, &error);
    if (!out) van_test::fail(__FILE__, __LINE__, "version 16: " + error);
    REQUIRE(out.has_value());
    CHECK(out->serialize() == v17);
    // The structure block is bounded by the strings block that follows it:
    // without FDT_END inside that bound the blob is still rejected.
    auto bad = v16;
    const uint32_t off_struct = be32(v17, 8);
    const uint32_t size_struct = be32(v17, 36);
    bad[off_struct + size_struct - 1] = 4;  // NOP instead of END
    CHECK(!Fdt::parse(bad, &error));
    // Strings before the structure block: bounded by totalsize instead.
    // (Header-only check: a reordered layout still needs FDT_END in range.)
    auto tiny = as_version_16(Fdt{}.serialize());
    CHECK(Fdt::parse(tiny, &error).has_value());
    // Version 15 and older stay unsupported.
    auto old = v16;
    set_be32(old, 20, 15);
    CHECK(!Fdt::parse(old, &error));
}

TEST(property_accessors_validate)
{
    FdtProperty p{"x", {0, 0, 1}};
    CHECK(!p.cells());
    CHECK(!p.u32());
    CHECK(!p.string());
    FdtProperty s{"s", {'a', 0, 'b', 0}};
    CHECK(!s.string());  // two strings
    auto list = s.strings();
    REQUIRE(list.has_value());
    CHECK_EQ(list->size(), 2u);
}
