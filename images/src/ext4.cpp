// SPDX-License-Identifier: GPL-2.0-or-later
//
// Empty ext4 file system writer. Layout: 4 KiB blocks, 32768 blocks per
// group, flex groups of 16 (bitmaps and inode tables of a flex group at the
// start of its first group), sparse_super backups in groups 0, 1 and powers of
// 3, 5 and 7, no reserved GDT blocks (no resize_inode). Inodes 1-10 are
// reserved (all zero except the journal, 8), 2 is the root directory, 11 is
// lost+found. metadata_csum checksums (crc32c seeded with the UUID) cover the
// superblock, group descriptors, bitmaps, inodes, directory blocks and extent
// blocks.
#include "van/images/ext4.hpp"

#include <algorithm>
#include <cstring>
#include <ctime>
#include <random>
#include <vector>

#include "errors.hpp"
#include "fileio.hpp"
#include "van/images/hash.hpp"

namespace van::images {

namespace {

constexpr std::uint32_t kBlock = 4096;
constexpr std::uint32_t kBlocksPerGroup = 8 * kBlock;
constexpr std::uint32_t kDescSize = 64;
constexpr std::uint32_t kFlexLog = 4;   // 16 groups per flex group
constexpr std::uint32_t kFirstIno = 11;
constexpr std::uint32_t kRootIno = 2;
constexpr std::uint32_t kJournalIno = 8;
constexpr std::uint32_t kLostFoundIno = 11;
constexpr std::uint32_t kLostFoundBlocks = 4;
constexpr std::uint32_t kExtraIsize = 32;
constexpr std::uint32_t kMaxExtentLen = 32768;

// Feature bits.
constexpr std::uint32_t kCompatHasJournal = 0x4, kCompatExtAttr = 0x8, kCompatDirIndex = 0x20;
constexpr std::uint32_t kIncompatFiletype = 0x2, kIncompatExtents = 0x40, kIncompat64bit = 0x80,
                        kIncompatFlexBg = 0x200;
constexpr std::uint32_t kRoSparseSuper = 0x1, kRoLargeFile = 0x2, kRoHugeFile = 0x8,
                        kRoDirNlink = 0x20, kRoExtraIsize = 0x40, kRoMetadataCsum = 0x400;

constexpr std::uint16_t kBgInodeUninit = 0x1, kBgInodeZeroed = 0x4;
constexpr std::uint32_t kExtentsFl = 0x80000;

void put16(unsigned char *p, std::uint32_t v)
{
    p[0] = std::uint8_t(v);
    p[1] = std::uint8_t(v >> 8);
}
void put32(unsigned char *p, std::uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = std::uint8_t(v >> (8 * i));
}
void put32be(unsigned char *p, std::uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = std::uint8_t(v >> (24 - 8 * i));
}

bool is_power_of(std::uint32_t n, std::uint32_t base)
{
    if (n == 0)
        return false;
    while (n % base == 0)
        n /= base;
    return n == 1;
}

bool group_has_super(std::uint32_t g)
{
    return g == 0 || g == 1 || is_power_of(g, 3) || is_power_of(g, 5) || is_power_of(g, 7);
}

std::uint32_t default_journal_blocks(std::uint64_t blocks)
{
    if (blocks < 32768)
        return 1024;
    if (blocks < 256 * 1024)
        return 4096;
    if (blocks < 512 * 1024)
        return 8192;
    if (blocks < 4096 * 1024)
        return 16384;
    if (blocks < 8192 * 1024)
        return 32768;
    if (blocks < 16384 * 1024)
        return 65536;
    if (blocks < 32768 * 1024)
        return 131072;
    return 262144;
}

class BlockMap {
public:
    explicit BlockMap(std::uint64_t n) : n_(n), bits_((n + 63) / 64, 0) {}
    bool used(std::uint64_t b) const { return (bits_[b / 64] >> (b % 64)) & 1; }
    void set(std::uint64_t b)
    {
        if (b >= n_ || used(b))
            throw Error("ext4: block " + std::to_string(b) + " allocated twice");
        bits_[b / 64] |= 1ull << (b % 64);
        count_++;
    }
    void set_range(std::uint64_t b, std::uint64_t len)
    {
        for (std::uint64_t i = 0; i < len; i++)
            set(b + i);
    }
    // First run of `len` free blocks at or after goal (then from 0).
    std::uint64_t alloc_contig(std::uint64_t goal, std::uint64_t len)
    {
        for (int pass = 0; pass < 2; pass++) {
            std::uint64_t start = pass == 0 ? goal : 0;
            std::uint64_t end = pass == 0 ? n_ : goal;
            std::uint64_t run = 0;
            for (std::uint64_t b = start; b < end; b++) {
                run = used(b) ? 0 : run + 1;
                if (run == len) {
                    set_range(b + 1 - len, len);
                    return b + 1 - len;
                }
            }
        }
        throw Error("ext4: no room for " + std::to_string(len) + " contiguous blocks");
    }
    // The free run starting at the first free block at or after goal, at most
    // max_len long.
    std::pair<std::uint64_t, std::uint64_t> alloc_run(std::uint64_t goal, std::uint64_t max_len)
    {
        for (int pass = 0; pass < 2; pass++) {
            std::uint64_t b = pass == 0 ? goal : 0;
            std::uint64_t end = pass == 0 ? n_ : goal;
            while (b < end && used(b))
                b++;
            if (b >= end)
                continue;
            std::uint64_t len = 0;
            while (b + len < n_ && len < max_len && !used(b + len))
                len++;
            set_range(b, len);
            return {b, len};
        }
        throw Error("ext4: file system full");
    }
    std::uint64_t count() const { return count_; }
    std::uint64_t used_in(std::uint64_t first, std::uint64_t len) const
    {
        std::uint64_t c = 0;
        for (std::uint64_t b = first; b < first + len; b++)
            c += used(b);
        return c;
    }

private:
    std::uint64_t n_;
    std::vector<std::uint64_t> bits_;
    std::uint64_t count_ = 0;
};

struct Geometry {
    std::uint64_t blocks = 0;
    std::uint32_t groups = 0;
    std::uint32_t ipg = 0;
    std::uint32_t itb = 0;   // inode table blocks per group
    std::uint32_t gdt_blocks = 0;
};

Geometry compute_geometry(std::uint64_t blocks, const Ext4Options &o)
{
    for (;;) {
        Geometry g;
        g.blocks = blocks;
        g.groups = std::uint32_t((blocks + kBlocksPerGroup - 1) / kBlocksPerGroup);
        std::uint64_t inodes = blocks * kBlock / o.bytes_per_inode;
        std::uint64_t ipg = (inodes + g.groups - 1) / g.groups;
        std::uint32_t ipb = kBlock / o.inode_size;
        ipg = std::max<std::uint64_t>(ipg, kFirstIno + 5);
        ipg = (ipg + ipb - 1) / ipb * ipb;
        ipg = std::min<std::uint64_t>(ipg, kBlocksPerGroup);   // one bitmap block
        ipg &= ~std::uint64_t(7);
        if (std::uint64_t(ipg) * g.groups > 0xFFFFFFFFull)
            ipg = (0xFFFFFFFFull / g.groups) / ipb * ipb & ~std::uint64_t(7);
        g.ipg = std::uint32_t(ipg);
        g.itb = std::uint32_t(std::uint64_t(g.ipg) * o.inode_size / kBlock);
        g.gdt_blocks = (g.groups * kDescSize + kBlock - 1) / kBlock;
        // Drop a last group too small for its own metadata (as mke2fs does).
        std::uint32_t last = g.groups - 1;
        std::uint64_t last_len = blocks - std::uint64_t(last) * kBlocksPerGroup;
        std::uint64_t overhead =
            (group_has_super(last) ? 1 + g.gdt_blocks : 0) + 2 + std::uint64_t(g.itb);
        if (g.groups > 1 && last_len < overhead + 50) {
            blocks -= last_len;
            continue;
        }
        if (last_len < overhead + 50)
            throw Error("ext4: file system too small");
        return g;
    }
}

struct Inode {
    unsigned char raw[4096]{};   // inode_size bytes used
};

} // namespace

static Ext4Info make_ext4_impl(const std::filesystem::path &file, const Ext4Options &opts,
                               const Progress &progress)
{
    if (opts.size_bytes < kExt4MinSize)
        throw Error("ext4: size must be at least " + std::to_string(kExt4MinSize >> 20) + " MiB");
    if (opts.inode_size < 256 || opts.inode_size > kBlock ||
        (opts.inode_size & (opts.inode_size - 1)))
        throw Error("ext4: inode size must be a power of two from 256 to 4096");
    if (opts.bytes_per_inode < kBlock || opts.bytes_per_inode > (64u << 20))
        throw Error("ext4: bytes per inode out of range");
    if (opts.reserved_percent > 50)
        throw Error("ext4: reserved percentage out of range");
    if (opts.label.size() > 16)
        throw Error("ext4: label longer than 16 bytes");

    const std::uint64_t requested_blocks = opts.size_bytes / kBlock;
    if (requested_blocks > kExt4MaxSize / kBlock)
        throw Error("ext4: file system larger than " + std::to_string(kExt4MaxSize >> 30) + " GiB");
    Geometry geo = compute_geometry(requested_blocks, opts);
    const std::uint64_t blocks = geo.blocks;
    const std::uint32_t groups = geo.groups;
    const std::uint32_t ipg = geo.ipg;
    const std::uint32_t isz = opts.inode_size;
    const std::uint32_t inodes = ipg * groups;
    if (inodes < kFirstIno + 1)
        throw Error("ext4: too few inodes");

    std::uint32_t jblocks = opts.journal_blocks ? opts.journal_blocks : default_journal_blocks(blocks);
    if (jblocks < 1024 || jblocks > 10240000 || jblocks > blocks / 2)
        throw Error("ext4: journal size out of range");

    // Identity.
    std::array<std::uint8_t, 16> uuid{}, hash_seed{};
    std::uint32_t now;
    if (opts.deterministic) {
        uuid = opts.uuid;
        for (int i = 0; i < 16; i++)
            hash_seed[i] = std::uint8_t(uuid[15 - i] ^ 0x5a);
        now = opts.timestamp;
    } else {
        std::random_device rd;
        for (int i = 0; i < 16; i += 4) {
            std::uint32_t r = rd(), s = rd();
            std::memcpy(&uuid[i], &r, 4);
            std::memcpy(&hash_seed[i], &s, 4);
        }
        uuid[6] = std::uint8_t((uuid[6] & 0x0F) | 0x40);
        uuid[8] = std::uint8_t((uuid[8] & 0x3F) | 0x80);
        now = std::uint32_t(std::time(nullptr));
    }
    const std::uint32_t seed = crc32c(~0u, uuid.data(), uuid.size());

    // Allocation.
    BlockMap map(blocks);
    for (std::uint32_t g = 0; g < groups; g++)
        if (group_has_super(g))
            map.set_range(std::uint64_t(g) * kBlocksPerGroup, 1 + geo.gdt_blocks);
    std::vector<std::uint64_t> bb(groups), ib(groups), it(groups);
    const std::uint32_t flex = 1u << kFlexLog;
    for (std::uint32_t leader = 0; leader < groups; leader += flex) {
        std::uint32_t end = std::min(groups, leader + flex);
        std::uint64_t goal = std::uint64_t(leader) * kBlocksPerGroup;
        for (std::uint32_t g = leader; g < end; g++)
            goal = (bb[g] = map.alloc_contig(goal, 1)) + 1;
        for (std::uint32_t g = leader; g < end; g++)
            goal = (ib[g] = map.alloc_contig(goal, 1)) + 1;
        for (std::uint32_t g = leader; g < end; g++)
            goal = (it[g] = map.alloc_contig(goal, geo.itb)) + geo.itb;
    }
    const std::uint64_t root_block = map.alloc_contig(it[0] + geo.itb, 1);
    const std::uint64_t lf_block = map.alloc_contig(root_block + 1, kLostFoundBlocks);

    // Journal: free runs from the start of the middle flex group.
    std::uint32_t mid = (groups / 2) & ~(flex - 1);
    std::uint64_t jgoal = std::uint64_t(mid) * kBlocksPerGroup;
    struct Ext { std::uint32_t logical; std::uint32_t len; std::uint64_t start; };
    std::vector<Ext> jext;
    std::uint32_t jdone = 0;
    while (jdone < jblocks) {
        auto [start, len] = map.alloc_run(jgoal, std::min<std::uint32_t>(kMaxExtentLen, jblocks - jdone));
        if (!jext.empty() && jext.back().start + jext.back().len == start &&
            jext.back().len + len <= kMaxExtentLen)
            jext.back().len += std::uint32_t(len);
        else
            jext.push_back({jdone, std::uint32_t(len), start});
        jdone += std::uint32_t(len);
        jgoal = start + len;
    }
    std::uint64_t jleaf = 0;
    const std::uint32_t leaf_max = (kBlock - 12) / 12;
    if (jext.size() > 4) {
        if (jext.size() > leaf_max)
            throw Error("ext4: journal too fragmented");
        jleaf = map.alloc_contig(jext.front().start, 1);
    }

    io::File f(file, io::File::Mode::Create);
    f.truncate(opts.size_bytes);
    report(progress, "mkfs", 0, groups);

    // Inode writer with checksums.
    auto inode_csum = [&](std::uint32_t ino, unsigned char *raw) {
        std::uint32_t gen = 0;
        unsigned char le[4];
        put32(le, ino);
        std::uint32_t s = crc32c(seed, le, 4);
        put32(le, gen);
        s = crc32c(s, le, 4);
        put16(raw + 0x7C, 0);
        put16(raw + 0x82, 0);
        std::uint32_t c = crc32c(s, raw, isz);
        put16(raw + 0x7C, c & 0xFFFF);
        put16(raw + 0x82, c >> 16);
    };
    auto dir_seed = [&](std::uint32_t ino) {
        unsigned char le[4];
        put32(le, ino);
        std::uint32_t s = crc32c(seed, le, 4);
        put32(le, 0);   // generation
        return crc32c(s, le, 4);
    };
    auto inode_offset = [&](std::uint32_t ino) {
        std::uint32_t g = (ino - 1) / ipg, idx = (ino - 1) % ipg;
        return it[g] * kBlock + std::uint64_t(idx) * isz;
    };
    auto base_inode = [&](unsigned char *raw, std::uint32_t mode, std::uint16_t links) {
        std::memset(raw, 0, isz);
        put16(raw + 0x00, mode);
        put32(raw + 0x08, now);
        put32(raw + 0x0C, now);
        put32(raw + 0x10, now);
        put16(raw + 0x1A, links);
        put32(raw + 0x20, kExtentsFl);
        put16(raw + 0x80, kExtraIsize);
        put32(raw + 0x90, now);   // crtime
    };
    auto extent_header = [](unsigned char *p, std::uint16_t entries, std::uint16_t max,
                            std::uint16_t depth) {
        put16(p, 0xF30A);
        put16(p + 2, entries);
        put16(p + 4, max);
        put16(p + 6, depth);
        put32(p + 8, 0);
    };
    auto extent = [](unsigned char *p, std::uint32_t logical, std::uint32_t len, std::uint64_t start) {
        put32(p, logical);
        put16(p + 4, len);
        put16(p + 6, std::uint32_t(start >> 32));
        put32(p + 8, std::uint32_t(start));
    };
    auto write_inode = [&](std::uint32_t ino, unsigned char *raw) {
        inode_csum(ino, raw);
        f.write_at(inode_offset(ino), raw, isz);
    };

    // Directory blocks.
    auto dirent = [](unsigned char *p, std::uint32_t ino, std::uint16_t rec_len, std::string_view name,
                     std::uint8_t type) {
        put32(p, ino);
        put16(p + 4, rec_len);
        p[6] = std::uint8_t(name.size());
        p[7] = type;
        std::memcpy(p + 8, name.data(), name.size());
    };
    auto dir_tail = [&](unsigned char *blk, std::uint32_t ino) {
        unsigned char *t = blk + kBlock - 12;
        put32(t, 0);
        put16(t + 4, 12);
        t[6] = 0;
        t[7] = 0xDE;
        put32(t + 8, crc32c(dir_seed(ino), blk, kBlock - 12));
    };
    {
        std::vector<unsigned char> blk(kBlock, 0);
        dirent(&blk[0], kRootIno, 12, ".", 2);
        dirent(&blk[12], kRootIno, 12, "..", 2);
        dirent(&blk[24], kLostFoundIno, std::uint16_t(kBlock - 12 - 24), "lost+found", 2);
        dir_tail(blk.data(), kRootIno);
        f.write_at(root_block * kBlock, blk.data(), kBlock);

        std::fill(blk.begin(), blk.end(), 0);
        dirent(&blk[0], kLostFoundIno, 12, ".", 2);
        dirent(&blk[12], kRootIno, std::uint16_t(kBlock - 12 - 12), "..", 2);
        dir_tail(blk.data(), kLostFoundIno);
        f.write_at(lf_block * kBlock, blk.data(), kBlock);
        for (std::uint32_t i = 1; i < kLostFoundBlocks; i++) {
            std::fill(blk.begin(), blk.end(), 0);
            dirent(&blk[0], 0, std::uint16_t(kBlock - 12), "", 0);
            dir_tail(blk.data(), kLostFoundIno);
            f.write_at((lf_block + i) * kBlock, blk.data(), kBlock);
        }
    }

    // Journal: superblock (jbd2, big endian) in its first block; the rest of
    // the journal stays zero; s_start = 0 means empty.
    {
        std::vector<unsigned char> jsb(kBlock, 0);
        put32be(&jsb[0x00], 0xC03B3998u);
        put32be(&jsb[0x04], 4);   // superblock v2
        put32be(&jsb[0x0C], kBlock);
        put32be(&jsb[0x10], jblocks);
        put32be(&jsb[0x14], 1);   // s_first
        put32be(&jsb[0x18], 1);   // s_sequence
        std::memcpy(&jsb[0x30], uuid.data(), 16);
        put32be(&jsb[0x40], 1);   // s_nr_users
        f.write_at(jext.front().start * kBlock, jsb.data(), kBlock);
    }

    // Inodes.
    Inode ino_buf;
    unsigned char *raw = ino_buf.raw;
    std::array<std::uint32_t, 17> jnl_backup{};
    {
        base_inode(raw, 040755, 3);
        put32(raw + 0x04, kBlock);
        put32(raw + 0x1C, kBlock / 512);
        extent_header(raw + 0x28, 1, 4, 0);
        extent(raw + 0x28 + 12, 0, 1, root_block);
        write_inode(kRootIno, raw);

        base_inode(raw, 040700, 2);
        put32(raw + 0x04, kLostFoundBlocks * kBlock);
        put32(raw + 0x1C, kLostFoundBlocks * kBlock / 512);
        extent_header(raw + 0x28, 1, 4, 0);
        extent(raw + 0x28 + 12, 0, kLostFoundBlocks, lf_block);
        write_inode(kLostFoundIno, raw);

        base_inode(raw, 0100600, 1);
        std::uint64_t jsize = std::uint64_t(jblocks) * kBlock;
        put32(raw + 0x04, std::uint32_t(jsize));
        put32(raw + 0x6C, std::uint32_t(jsize >> 32));
        std::uint64_t iblocks = (std::uint64_t(jblocks) + (jleaf ? 1 : 0)) * (kBlock / 512);
        put32(raw + 0x1C, std::uint32_t(iblocks));
        put16(raw + 0x74, std::uint32_t(iblocks >> 32));
        if (!jleaf) {
            extent_header(raw + 0x28, std::uint16_t(jext.size()), 4, 0);
            for (std::size_t i = 0; i < jext.size(); i++)
                extent(raw + 0x28 + 12 + 12 * i, jext[i].logical, jext[i].len, jext[i].start);
        } else {
            extent_header(raw + 0x28, 1, 4, 1);
            unsigned char *idx = raw + 0x28 + 12;
            put32(idx, 0);
            put32(idx + 4, std::uint32_t(jleaf));
            put16(idx + 8, std::uint32_t(jleaf >> 32));
            std::vector<unsigned char> leaf(kBlock, 0);
            extent_header(leaf.data(), std::uint16_t(jext.size()), std::uint16_t(leaf_max), 0);
            for (std::size_t i = 0; i < jext.size(); i++)
                extent(&leaf[12 + 12 * i], jext[i].logical, jext[i].len, jext[i].start);
            std::uint32_t tail_off = 12 + 12 * leaf_max;
            put32(&leaf[tail_off], crc32c(dir_seed(kJournalIno), leaf.data(), tail_off));
            f.write_at(jleaf * kBlock, leaf.data(), kBlock);
        }
        for (int i = 0; i < 15; i++) {
            const unsigned char *w = raw + 0x28 + 4 * i;
            jnl_backup[i] = std::uint32_t(w[0]) | (std::uint32_t(w[1]) << 8) |
                            (std::uint32_t(w[2]) << 16) | (std::uint32_t(w[3]) << 24);
        }
        jnl_backup[15] = std::uint32_t(jsize >> 32);
        jnl_backup[16] = std::uint32_t(jsize);
        write_inode(kJournalIno, raw);
    }

    // Group descriptors and bitmaps.
    std::vector<unsigned char> gdt(std::size_t(geo.gdt_blocks) * kBlock, 0);
    std::uint64_t free_blocks_total = 0;
    std::uint32_t free_inodes_total = 0;
    std::vector<unsigned char> bitmap(kBlock);
    for (std::uint32_t g = 0; g < groups; g++) {
        std::uint64_t first = std::uint64_t(g) * kBlocksPerGroup;
        std::uint64_t len = std::min<std::uint64_t>(kBlocksPerGroup, blocks - first);
        // Block bitmap; bits past the end of the file system are set.
        std::fill(bitmap.begin(), bitmap.end(), 0);
        std::uint64_t used = 0;
        for (std::uint64_t i = 0; i < kBlocksPerGroup; i++) {
            bool u = i >= len || map.used(first + i);
            if (u)
                bitmap[i / 8] = std::uint8_t(bitmap[i / 8] | (1u << (i % 8)));
            if (i < len && u)
                used++;
        }
        std::uint64_t free_blocks = len - used;
        std::uint32_t bcsum = crc32c(seed, bitmap.data(), kBlocksPerGroup / 8);
        f.write_sparse_at(bb[g] * kBlock, bitmap.data(), kBlock);

        // Inode bitmap; bits past inodes_per_group are set.
        std::fill(bitmap.begin(), bitmap.end(), 0);
        std::uint32_t used_inodes = g == 0 ? kFirstIno : 0;
        for (std::uint32_t i = 0; i < kBlock * 8; i++)
            if (i < used_inodes || i >= ipg)
                bitmap[i / 8] = std::uint8_t(bitmap[i / 8] | (1u << (i % 8)));
        std::uint32_t icsum = crc32c(seed, bitmap.data(), ipg / 8);
        f.write_sparse_at(ib[g] * kBlock, bitmap.data(), kBlock);

        std::uint32_t free_inodes = ipg - used_inodes;
        std::uint16_t flags = kBgInodeZeroed | (used_inodes == 0 ? kBgInodeUninit : 0);
        unsigned char *d = &gdt[std::size_t(g) * kDescSize];
        put32(d + 0x00, std::uint32_t(bb[g]));
        put32(d + 0x04, std::uint32_t(ib[g]));
        put32(d + 0x08, std::uint32_t(it[g]));
        put16(d + 0x0C, std::uint32_t(free_blocks & 0xFFFF));
        put16(d + 0x0E, free_inodes & 0xFFFF);
        put16(d + 0x10, g == 0 ? 2 : 0);
        put16(d + 0x12, flags);
        put16(d + 0x18, bcsum & 0xFFFF);
        put16(d + 0x1A, icsum & 0xFFFF);
        put16(d + 0x1C, (ipg - used_inodes) & 0xFFFF);
        put32(d + 0x20, std::uint32_t(bb[g] >> 32));
        put32(d + 0x24, std::uint32_t(ib[g] >> 32));
        put32(d + 0x28, std::uint32_t(it[g] >> 32));
        put16(d + 0x2C, std::uint32_t(free_blocks >> 16));
        put16(d + 0x2E, free_inodes >> 16);
        put16(d + 0x32, (ipg - used_inodes) >> 16);
        put16(d + 0x38, bcsum >> 16);
        put16(d + 0x3A, icsum >> 16);
        unsigned char le[4];
        put32(le, g);
        std::uint32_t c = crc32c(seed, le, 4);
        c = crc32c(c, d, 0x1E);
        unsigned char zero[2] = {0, 0};
        c = crc32c(c, zero, 2);
        c = crc32c(c, d + 0x20, kDescSize - 0x20);
        put16(d + 0x1E, c & 0xFFFF);

        free_blocks_total += free_blocks;
        free_inodes_total += free_inodes;
        report(progress, "mkfs", g + 1, groups);
    }

    // Superblock.
    unsigned char sb[1024]{};
    const std::uint64_t r_blocks = blocks * opts.reserved_percent / 100;
    put32(sb + 0x00, inodes);
    put32(sb + 0x04, std::uint32_t(blocks));
    put32(sb + 0x08, std::uint32_t(r_blocks));
    put32(sb + 0x0C, std::uint32_t(free_blocks_total));
    put32(sb + 0x10, free_inodes_total);
    put32(sb + 0x14, 0);                      // s_first_data_block
    put32(sb + 0x18, 2);                      // log2(4096) - 10
    put32(sb + 0x1C, 2);
    put32(sb + 0x20, kBlocksPerGroup);
    put32(sb + 0x24, kBlocksPerGroup);
    put32(sb + 0x28, ipg);
    put32(sb + 0x30, now);                    // s_wtime
    put16(sb + 0x36, 0xFFFF);                 // s_max_mnt_count: -1
    put16(sb + 0x38, 0xEF53);
    put16(sb + 0x3A, 1);                      // clean
    put16(sb + 0x3C, 1);                      // errors: continue
    put32(sb + 0x40, now);                    // s_lastcheck
    put32(sb + 0x4C, 1);                      // dynamic revision
    put32(sb + 0x54, kFirstIno);
    put16(sb + 0x58, isz);
    put32(sb + 0x5C, kCompatHasJournal | kCompatExtAttr | kCompatDirIndex);
    put32(sb + 0x60, kIncompatFiletype | kIncompatExtents | kIncompat64bit | kIncompatFlexBg);
    put32(sb + 0x64, kRoSparseSuper | kRoLargeFile | kRoHugeFile | kRoDirNlink | kRoExtraIsize |
                         kRoMetadataCsum);
    std::memcpy(sb + 0x68, uuid.data(), 16);
    std::memcpy(sb + 0x78, opts.label.data(), opts.label.size());
    put32(sb + 0xE0, kJournalIno);
    std::memcpy(sb + 0xEC, hash_seed.data(), 16);
    sb[0xFC] = 1;                             // half_md4
    sb[0xFD] = 1;                             // s_jnl_backup_type: EXT3_JNL_BACKUP_BLOCKS
    put16(sb + 0xFE, kDescSize);
    put32(sb + 0x100, 0x0C);                  // default mount options: user_xattr, acl
    put32(sb + 0x108, now);                   // s_mkfs_time
    for (int i = 0; i < 17; i++)
        put32(sb + 0x10C + 4 * i, jnl_backup[i]);
    put32(sb + 0x150, std::uint32_t(blocks >> 32));
    put32(sb + 0x154, std::uint32_t(r_blocks >> 32));
    put32(sb + 0x158, std::uint32_t(free_blocks_total >> 32));
    put16(sb + 0x15C, kExtraIsize);
    put16(sb + 0x15E, kExtraIsize);
    put32(sb + 0x160, 0x2);                   // s_flags: unsigned directory hash
    sb[0x174] = kFlexLog;
    sb[0x175] = 1;                            // crc32c

    auto write_super = [&](std::uint32_t g, std::uint64_t byte_off) {
        put16(sb + 0x5A, g);
        put32(sb + 0x3FC, crc32c(~0u, sb, 0x3FC));
        f.write_at(byte_off, sb, sizeof sb);
    };
    for (std::uint32_t g = 0; g < groups; g++) {
        if (!group_has_super(g))
            continue;
        std::uint64_t first = std::uint64_t(g) * kBlocksPerGroup;
        write_super(g, g == 0 ? 1024 : first * kBlock);
        f.write_sparse_at((first + 1) * kBlock, gdt.data(), gdt.size());
    }
    f.sync();
    f.close();

    Ext4Info info;
    info.blocks = blocks;
    info.groups = groups;
    info.inodes = inodes;
    info.inodes_per_group = ipg;
    info.journal_blocks = jblocks;
    info.free_blocks = free_blocks_total;
    info.free_inodes = free_inodes_total;
    return info;
}

Ext4Info make_ext4(const std::filesystem::path &file, const Ext4Options &opts,
                   const Progress &progress)
{
    return as_error([&] { return make_ext4_impl(file, opts, progress); });
}

} // namespace van::images
