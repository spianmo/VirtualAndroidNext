// SPDX-License-Identifier: GPL-2.0-or-later
//
// Zip reader against the test zip writer; ext4 writer against an
// independent reader that checks every structure and checksum.
#include <cstring>
#include <map>
#include <set>

#include "check.hpp"
#include "fileio.hpp"
#include "testutil.hpp"
#include "van/images/ext4.hpp"
#include "van/images/hash.hpp"
#include "zip.hpp"

using namespace van::images;
namespace fs = std::filesystem;

namespace {

std::string pattern(std::size_t n, unsigned seed)
{
    std::string s(n, '\0');
    std::uint32_t x = seed * 2654435761u + 1;
    for (auto &c : s) {
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        c = char(x % 7 == 0 ? 'a' : x);   // compressible, not trivial
    }
    return s;
}

std::string extract_all(const zip::Reader &r, const zip::Entry &e)
{
    std::string out;
    r.extract(e, [&](const unsigned char *d, std::size_t n) { out.append(reinterpret_cast<const char *>(d), n); });
    return out;
}

} // namespace

TEST(zip, stored_and_deflate)
{
    fs::path dir = vt::scratch("zip-basic");
    std::vector<vt::ZipMember> members = {
        {"top/", "", false, 040755},
        {"top/stored.bin", pattern(3000, 1), false, 0100644},
        {"top/deflated.bin", pattern(5 << 20, 2), true, 0100644},
        {"top/empty", "", true, 0100644},
    };
    for (bool z64 : {false, true}) {
        fs::path f = dir / (z64 ? "z64.zip" : "plain.zip");
        vt::write_zip(f, members, {z64, z64 ? "" : "a comment"});
        zip::Reader r(f);
        CHECK_EQ(r.entries().size(), members.size());
        CHECK(r.entries()[0].is_dir());
        for (std::size_t i = 1; i < members.size(); i++) {
            const zip::Entry *e = r.find(members[i].name);
            CHECK(e != nullptr);
            CHECK_EQ(e->size, std::uint64_t(members[i].data.size()));
            CHECK_EQ(extract_all(r, *e), members[i].data);
        }
        CHECK_EQ(r.find("top/deflated.bin")->method, std::uint16_t(8));
        CHECK_EQ(r.find("top/stored.bin")->method, std::uint16_t(0));
        std::uint64_t last = 0;
        r.extract(*r.find("top/deflated.bin"), [](const unsigned char *, std::size_t) {},
                  [&](std::string_view, std::uint64_t done, std::uint64_t) {
                      CHECK(done >= last);
                      last = done;
                      return true;
                  });
        CHECK(last > 0);
    }
}

TEST(zip, deflate_output_pending_after_last_input)
{
    // Zero-filled members just above the 1 MiB output chunk: inflate takes the
    // last input byte while output is still pending, and must be called again
    // with no input to drain it (1 MiB + 79 bytes reproduced the bug).
    fs::path dir = vt::scratch("zip-drain");
    std::vector<vt::ZipMember> members;
    for (std::size_t extra : {std::size_t(7), std::size_t(79), std::size_t(130), std::size_t(170),
                              std::size_t(193), std::size_t(1000)})
        members.push_back({"zero-" + std::to_string(extra), std::string((1u << 20) + extra, '\0'),
                           true, 0100644});
    members.push_back({"zero-2m", std::string((2u << 20) + 79, '\0'), true, 0100644});
    vt::write_zip(dir / "zeros.zip", members);
    zip::Reader r(dir / "zeros.zip");
    for (const auto &m : members) {
        const zip::Entry *e = r.find(m.name);
        CHECK(e != nullptr);
        CHECK_EQ(e->method, std::uint16_t(8));
        CHECK_EQ(extract_all(r, *e), m.data);
    }
    // A deflate stream cut short (central directory size reduced) is still
    // reported as truncated.
    std::string bytes = io::read_file(dir / "zeros.zip");
    std::size_t cd = bytes.find("PK\x01\x02");
    CHECK(cd != std::string::npos);
    std::uint32_t csize = 0;
    std::memcpy(&csize, bytes.data() + cd + 20, 4);
    CHECK(csize > 8);
    csize -= 8;
    std::memcpy(bytes.data() + cd + 20, &csize, 4);
    io::write_file_atomic(dir / "cut.zip", bytes);
    zip::Reader cut(dir / "cut.zip");
    CHECK_THROWS_WITH(extract_all(cut, cut.entries().front()), "truncated deflate stream");
}

TEST(zip, corruption_and_cancel)
{
    fs::path dir = vt::scratch("zip-bad");
    std::string data = pattern(200000, 3);
    vt::write_zip(dir / "a.zip", {{"x.bin", data, true, 0100644}, {"y.bin", data, false, 0100644}});
    {
        zip::Reader r(dir / "a.zip");
        CHECK_THROWS_WITH(r.extract(*r.find("x.bin"), [](const unsigned char *, std::size_t) {},
                                    [](std::string_view, std::uint64_t, std::uint64_t) { return false; }),
                          "cancelled");
    }
    // Flip a byte of the stored entry's data: CRC mismatch.
    std::string bytes = io::read_file(dir / "a.zip");
    std::size_t at = bytes.find(data.substr(0, 64), bytes.find("y.bin"));
    CHECK(at != std::string::npos);
    bytes[at + 100] ^= 0x40;
    io::write_file_atomic(dir / "b.zip", bytes);
    {
        zip::Reader r(dir / "b.zip");
        CHECK_THROWS_WITH(extract_all(r, *r.find("y.bin")), "CRC-32");
    }
    // Truncated archive: no end of central directory.
    io::write_file_atomic(dir / "c.zip", bytes.substr(0, bytes.size() - 30));
    CHECK_THROWS(zip::Reader(dir / "c.zip"));
    io::write_file_atomic(dir / "d.zip", "not a zip file at all, just text that is long enough");
    CHECK_THROWS_WITH(zip::Reader(dir / "d.zip"), "not a zip");
}

TEST(zip, safe_paths)
{
    CHECK_EQ(zip::safe_relative_path("a/b/c.img"), std::string("a/b/c.img"));
    CHECK_EQ(zip::safe_relative_path("./a//b"), std::string("a/b"));
    CHECK_EQ(zip::safe_relative_path("/etc/passwd"), std::string());
    CHECK_EQ(zip::safe_relative_path("a/../../x"), std::string());
    CHECK_EQ(zip::safe_relative_path("a\\b"), std::string());
    CHECK_EQ(zip::safe_relative_path("C:/x"), std::string());
    CHECK_EQ(zip::safe_relative_path(""), std::string());
}

namespace {

// Independent ext4 reader for the checks below.
struct Ext4Reader {
    io::File f;
    unsigned char sb[1024];
    std::uint32_t bs = 0, groups = 0, ipg = 0, isz = 0, bpg = 0, desc = 0;
    std::uint64_t blocks = 0;
    std::uint32_t seed = 0;
    std::vector<unsigned char> gdt;

    static std::uint16_t r16(const unsigned char *p) { return std::uint16_t(p[0] | (p[1] << 8)); }
    static std::uint32_t r32(const unsigned char *p)
    {
        return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
               (std::uint32_t(p[3]) << 24);
    }
    static std::uint32_t r32be(const unsigned char *p)
    {
        return (std::uint32_t(p[0]) << 24) | (std::uint32_t(p[1]) << 16) | (std::uint32_t(p[2]) << 8) | p[3];
    }

    explicit Ext4Reader(const fs::path &p) : f(p, io::File::Mode::Read)
    {
        f.read_at(1024, sb, sizeof sb);
        CHECK_EQ(r16(sb + 0x38), std::uint16_t(0xEF53));
        CHECK_EQ(r32(sb + 0x3FC), crc32c(~0u, sb, 0x3FC));
        bs = 1024u << r32(sb + 0x18);
        bpg = r32(sb + 0x20);
        ipg = r32(sb + 0x28);
        isz = r16(sb + 0x58);
        desc = r16(sb + 0xFE);
        blocks = r32(sb + 0x04) | (std::uint64_t(r32(sb + 0x150)) << 32);
        groups = std::uint32_t((blocks + bpg - 1) / bpg);
        seed = crc32c(~0u, sb + 0x68, 16);
        gdt.resize(std::size_t(groups) * desc);
        f.read_at(bs, gdt.data(), gdt.size());
    }
    const unsigned char *gd(std::uint32_t g) const { return &gdt[std::size_t(g) * desc]; }
    std::uint64_t gd64(std::uint32_t g, int lo, int hi) const
    {
        return r32(gd(g) + lo) | (std::uint64_t(r32(gd(g) + hi)) << 32);
    }
    std::vector<unsigned char> block(std::uint64_t b) const
    {
        std::vector<unsigned char> v(bs);
        f.read_at(b * bs, v.data(), bs);
        return v;
    }
    std::vector<unsigned char> inode(std::uint32_t ino) const
    {
        std::uint32_t g = (ino - 1) / ipg, idx = (ino - 1) % ipg;
        std::uint64_t it = gd64(g, 0x08, 0x28);
        std::vector<unsigned char> v(isz);
        f.read_at(it * bs + std::uint64_t(idx) * isz, v.data(), isz);
        return v;
    }
    std::uint32_t inode_seed(std::uint32_t ino, const std::vector<unsigned char> &raw) const
    {
        unsigned char le[4] = {std::uint8_t(ino), std::uint8_t(ino >> 8), std::uint8_t(ino >> 16), std::uint8_t(ino >> 24)};
        std::uint32_t s = crc32c(seed, le, 4);
        return crc32c(s, raw.data() + 0x64, 4);   // i_generation
    }
    void check_inode_csum(std::uint32_t ino) const
    {
        auto raw = inode(ino);
        std::uint32_t stored = r16(&raw[0x7C]) | (std::uint32_t(r16(&raw[0x82])) << 16);
        raw[0x7C] = raw[0x7D] = raw[0x82] = raw[0x83] = 0;
        CHECK_EQ(crc32c(inode_seed(ino, inode(ino)), raw.data(), raw.size()), stored);
    }
    // Physical blocks of an extent-mapped inode (depth 0 or 1).
    std::vector<std::pair<std::uint64_t, std::uint32_t>> extents(std::uint32_t ino) const
    {
        auto raw = inode(ino);
        CHECK(r32(&raw[0x20]) & 0x80000);
        const unsigned char *h = &raw[0x28];
        CHECK_EQ(r16(h), std::uint16_t(0xF30A));
        std::vector<std::pair<std::uint64_t, std::uint32_t>> out;
        auto leaf = [&](const unsigned char *hh) {
            for (int i = 0; i < r16(hh + 2); i++) {
                const unsigned char *e = hh + 12 + 12 * i;
                out.emplace_back(r32(e + 8) | (std::uint64_t(r16(e + 6)) << 32), r16(e + 4));
            }
        };
        if (r16(h + 6) == 0) {
            leaf(h);
        } else {
            CHECK_EQ(r16(h + 6), std::uint16_t(1));
            for (int i = 0; i < r16(h + 2); i++) {
                const unsigned char *ix = h + 12 + 12 * i;
                std::uint64_t lb = r32(ix + 4) | (std::uint64_t(r16(ix + 8)) << 32);
                auto blk = block(lb);
                CHECK_EQ(r16(&blk[0]), std::uint16_t(0xF30A));
                std::uint32_t tail = 12 + 12 * r16(&blk[4]);
                CHECK_EQ(r32(&blk[tail]), crc32c(inode_seed(ino, raw), blk.data(), tail));
                leaf(blk.data());
            }
        }
        return out;
    }
    std::map<std::string, std::uint32_t> dir_entries(std::uint32_t ino) const
    {
        std::map<std::string, std::uint32_t> names;
        auto raw = inode(ino);
        for (auto [start, len] : extents(ino))
            for (std::uint32_t i = 0; i < len; i++) {
                auto blk = block(start + i);
                // Tail with the directory block checksum.
                const unsigned char *t = &blk[bs - 12];
                CHECK_EQ(r16(t + 4), std::uint16_t(12));
                CHECK_EQ(t[7], std::uint8_t(0xDE));
                CHECK_EQ(r32(t + 8), crc32c(inode_seed(ino, raw), blk.data(), bs - 12));
                std::uint32_t off = 0;
                while (off < bs - 12) {
                    std::uint32_t dino = r32(&blk[off]);
                    std::uint16_t rec = r16(&blk[off + 4]);
                    CHECK(rec >= 12 && off + rec <= bs - 12);
                    if (dino)
                        names[std::string(reinterpret_cast<const char *>(&blk[off + 8]), blk[off + 6])] = dino;
                    off += rec;
                }
                CHECK_EQ(off, bs - 12);
            }
        return names;
    }
};

bool bit(const std::vector<unsigned char> &b, std::uint64_t i) { return (b[i / 8] >> (i % 8)) & 1; }

void check_ext4(const fs::path &p, const Ext4Info &info)
{
    Ext4Reader r(p);
    CHECK_EQ(r.bs, 4096u);
    CHECK_EQ(r.isz, 256u);
    CHECK_EQ(r.desc, 64u);
    CHECK_EQ(r.blocks, info.blocks);
    CHECK_EQ(r.groups, info.groups);
    CHECK_EQ(Ext4Reader::r32(r.sb + 0x00), r.ipg * r.groups);
    // Features: has_journal ext_attr dir_index / filetype extent 64bit flex_bg /
    // sparse_super large_file huge_file dir_nlink extra_isize metadata_csum.
    CHECK_EQ(Ext4Reader::r32(r.sb + 0x5C), 0x4u | 0x8u | 0x20u);
    CHECK_EQ(Ext4Reader::r32(r.sb + 0x60), 0x2u | 0x40u | 0x80u | 0x200u);
    CHECK_EQ(Ext4Reader::r32(r.sb + 0x64), 0x1u | 0x2u | 0x8u | 0x20u | 0x40u | 0x400u);
    CHECK_EQ(r.sb[0x175], std::uint8_t(1));
    CHECK_EQ(Ext4Reader::r32(r.sb + 0xE0), 8u);
    CHECK_EQ(Ext4Reader::r16(r.sb + 0x3A), std::uint16_t(1));

    std::uint64_t free_blocks = 0, free_inodes = 0;
    for (std::uint32_t g = 0; g < r.groups; g++) {
        const unsigned char *d = r.gd(g);
        // Descriptor checksum.
        std::vector<unsigned char> tmp(d, d + r.desc);
        tmp[0x1E] = tmp[0x1F] = 0;
        unsigned char le[4] = {std::uint8_t(g), std::uint8_t(g >> 8), std::uint8_t(g >> 16), std::uint8_t(g >> 24)};
        std::uint32_t c = crc32c(crc32c(r.seed, le, 4), tmp.data(), r.desc);
        CHECK_EQ(Ext4Reader::r16(d + 0x1E), std::uint16_t(c & 0xFFFF));
        // Bitmaps and their checksums.
        auto bb = r.block(r.gd64(g, 0x00, 0x20));
        auto ib = r.block(r.gd64(g, 0x04, 0x24));
        std::uint32_t bc = crc32c(r.seed, bb.data(), r.bpg / 8);
        std::uint32_t ic = crc32c(r.seed, ib.data(), r.ipg / 8);
        CHECK_EQ(Ext4Reader::r16(d + 0x18) | (std::uint32_t(Ext4Reader::r16(d + 0x38)) << 16), bc);
        CHECK_EQ(Ext4Reader::r16(d + 0x1A) | (std::uint32_t(Ext4Reader::r16(d + 0x3A)) << 16), ic);
        std::uint64_t first = std::uint64_t(g) * r.bpg;
        std::uint64_t len = std::min<std::uint64_t>(r.bpg, r.blocks - first);
        std::uint64_t fb = 0;
        for (std::uint64_t i = 0; i < r.bpg; i++) {
            if (i >= len)
                CHECK(bit(bb, i));   // padding past the end
            else if (!bit(bb, i))
                fb++;
        }
        CHECK_EQ(fb, std::uint64_t(Ext4Reader::r16(d + 0x0C) | (std::uint32_t(Ext4Reader::r16(d + 0x2C)) << 16)));
        std::uint32_t fi = 0;
        for (std::uint32_t i = 0; i < r.ipg; i++)
            fi += !bit(ib, i);
        for (std::uint32_t i = r.ipg; i < r.bs * 8; i++)
            CHECK(bit(ib, i));
        CHECK_EQ(fi, std::uint32_t(Ext4Reader::r16(d + 0x0E)));
        free_blocks += fb;
        free_inodes += fi;
        // Metadata of every group is marked in its bitmap (flex_bg: in the leader's).
        std::uint64_t mb = r.gd64(g, 0x00, 0x20), mi = r.gd64(g, 0x04, 0x24), mt = r.gd64(g, 0x08, 0x28);
        auto marked = [&](std::uint64_t blk) {
            std::uint32_t og = std::uint32_t(blk / r.bpg);
            auto obb = r.block(r.gd64(og, 0x00, 0x20));
            return bit(obb, blk % r.bpg);
        };
        CHECK(marked(mb));
        CHECK(marked(mi));
        CHECK(marked(mt));
        CHECK(marked(mt + r.ipg * r.isz / r.bs - 1));
    }
    std::uint64_t sb_free = Ext4Reader::r32(r.sb + 0x0C) | (std::uint64_t(Ext4Reader::r32(r.sb + 0x158)) << 32);
    CHECK_EQ(sb_free, free_blocks);
    CHECK_EQ(std::uint64_t(Ext4Reader::r32(r.sb + 0x10)), free_inodes);
    CHECK_EQ(free_blocks, info.free_blocks);

    for (std::uint32_t ino : {2u, 8u, 11u})
        r.check_inode_csum(ino);
    auto root = r.dir_entries(2);
    CHECK_EQ(root.size(), std::size_t(3));
    CHECK_EQ(root.at("."), 2u);
    CHECK_EQ(root.at(".."), 2u);
    CHECK_EQ(root.at("lost+found"), 11u);
    auto lf = r.dir_entries(11);
    CHECK_EQ(lf.size(), std::size_t(2));
    CHECK_EQ(lf.at(".."), 2u);
    // Journal: extents cover the size, the first block is a clean jbd2 v2 superblock.
    auto jraw = r.inode(8);
    std::uint64_t jsize = Ext4Reader::r32(&jraw[4]) | (std::uint64_t(Ext4Reader::r32(&jraw[0x6C])) << 32);
    std::uint64_t mapped = 0;
    auto ext = r.extents(8);
    for (auto [s, l] : ext)
        mapped += l;
    CHECK_EQ(mapped * r.bs, jsize);
    CHECK_EQ(std::uint32_t(jsize / r.bs), info.journal_blocks);
    auto jsb = r.block(ext.front().first);
    CHECK_EQ(Ext4Reader::r32be(&jsb[0]), 0xC03B3998u);
    CHECK_EQ(Ext4Reader::r32be(&jsb[4]), 4u);
    CHECK_EQ(Ext4Reader::r32be(&jsb[0x0C]), r.bs);
    CHECK_EQ(Ext4Reader::r32be(&jsb[0x10]), info.journal_blocks);
    CHECK_EQ(Ext4Reader::r32be(&jsb[0x1C]), 0u);   // s_start: empty
    CHECK(std::memcmp(&jsb[0x30], r.sb + 0x68, 16) == 0);
    // The journal backup in the superblock matches i_block.
    CHECK(std::memcmp(r.sb + 0x10C, &jraw[0x28], 60) == 0);
    // A backup superblock in group 1 carries its group number.
    if (r.groups > 1) {
        unsigned char b[1024];
        r.f.read_at(std::uint64_t(r.bpg) * r.bs, b, sizeof b);
        CHECK_EQ(Ext4Reader::r16(b + 0x5A), std::uint16_t(1));
        CHECK_EQ(Ext4Reader::r32(b + 0x3FC), crc32c(~0u, b, 0x3FC));
    }
}

} // namespace

TEST(ext4, sizes_and_structure)
{
    fs::path dir = vt::scratch("ext4");
    for (std::uint64_t mib : {16ull, 64ull, 129ull, 1024ull + 4, 20480ull}) {
        Ext4Options o;
        o.size_bytes = mib << 20;
        o.deterministic = true;
        o.timestamp = 1700000000;
        for (int i = 0; i < 16; i++)
            o.uuid[i] = std::uint8_t(0x10 + i);
        o.label = "data";
        fs::path f = dir / ("fs-" + std::to_string(mib) + ".img");
        Ext4Info info = make_ext4(f, o);
        CHECK_EQ(fs::file_size(f), o.size_bytes);
        check_ext4(f, info);
        fs::remove(f);
    }
}

TEST(ext4, journal_fragmented_into_a_tree)
{
    // A journal longer than one extent and broken by backup superblocks
    // needs an extent leaf block.
    fs::path dir = vt::scratch("ext4-tree");
    Ext4Options o;
    o.size_bytes = 3ull << 30;
    o.journal_blocks = 200000;
    o.deterministic = true;
    fs::path f = dir / "fs.img";
    Ext4Info info = make_ext4(f, o);
    Ext4Reader r(f);
    CHECK(r.extents(8).size() > 4);
    check_ext4(f, info);
}

TEST(ext4, deterministic_and_sparse)
{
    fs::path dir = vt::scratch("ext4-det");
    Ext4Options o;
    o.size_bytes = 64ull << 20;
    o.deterministic = true;
    o.timestamp = 1;
    make_ext4(dir / "a.img", o);
    make_ext4(dir / "b.img", o);
    CHECK(io::read_file(dir / "a.img", 128 << 20) == io::read_file(dir / "b.img", 128 << 20));
    o.deterministic = false;
    make_ext4(dir / "c.img", o);
    make_ext4(dir / "d.img", o);
    CHECK(io::read_file(dir / "c.img", 128 << 20) != io::read_file(dir / "d.img", 128 << 20));
}

TEST(ext4, rejects_bad_options)
{
    fs::path f = vt::scratch("ext4-bad") / "x.img";
    Ext4Options o;
    o.size_bytes = 1 << 20;
    CHECK_THROWS(make_ext4(f, o));
    o.size_bytes = 64 << 20;
    o.inode_size = 300;
    CHECK_THROWS(make_ext4(f, o));
    o.inode_size = 256;
    o.label = std::string(17, 'x');
    CHECK_THROWS(make_ext4(f, o));
    o.label.clear();
    o.size_bytes = kExt4MaxSize + 4096;
    CHECK_THROWS(make_ext4(f, o));
    o.size_bytes = 64 << 20;
    CHECK_THROWS_WITH(make_ext4(f, o, [](std::string_view, std::uint64_t, std::uint64_t) { return false; }),
                      "cancelled");
}
