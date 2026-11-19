// SPDX-License-Identifier: GPL-2.0-or-later
#include "gpt.hpp"

#include <cstring>
#include <vector>

#include "fileio.hpp"
#include "van/images/common.hpp"

namespace van::images::gpt {

namespace {

std::uint32_t le32(const unsigned char *p)
{
    return std::uint32_t(p[0]) | (std::uint32_t(p[1]) << 8) | (std::uint32_t(p[2]) << 16) |
           (std::uint32_t(p[3]) << 24);
}
std::uint64_t le64(const unsigned char *p) { return le32(p) | (std::uint64_t(le32(p + 4)) << 32); }

} // namespace

Table read(const std::filesystem::path &image)
{
    Table t;
    io::File f(image, io::File::Mode::Read);
    std::uint64_t size = f.size();
    for (std::uint32_t sector : {512u, 4096u}) {
        unsigned char h[92];
        if (size < sector + sizeof h)
            continue;
        f.read_at(sector, h, sizeof h);
        if (std::memcmp(h, "EFI PART", 8) != 0)
            continue;
        std::uint64_t entries_lba = le64(h + 72);
        std::uint32_t count = le32(h + 80);
        std::uint32_t esize = le32(h + 84);
        if (esize < 128 || esize > 4096 || count > 1024)
            throw Error(image.string() + ": implausible GPT header");
        std::uint64_t off = entries_lba * sector;
        if (off + std::uint64_t(count) * esize > size)
            throw Error(image.string() + ": GPT entries beyond the end of the file");
        std::vector<unsigned char> buf(std::size_t(count) * esize);
        f.read_at(off, buf.data(), buf.size());
        t.present = true;
        t.sector_size = sector;
        for (std::uint32_t i = 0; i < count; i++) {
            const unsigned char *e = &buf[std::size_t(i) * esize];
            bool used = false;
            for (int k = 0; k < 16; k++)
                used = used || e[k];
            if (!used)
                continue;
            Partition p;
            p.first_lba = le64(e + 32);
            p.last_lba = le64(e + 40);
            for (int k = 0; k < 36; k++) {
                std::uint16_t c = std::uint16_t(e[56 + 2 * k] | (e[57 + 2 * k] << 8));
                if (c == 0)
                    break;
                p.name.push_back(c < 0x80 ? char(c) : '?');
            }
            t.partitions.push_back(std::move(p));
        }
        return t;
    }
    return t;
}

bool is_ext4(const std::filesystem::path &image, std::uint64_t offset)
{
    io::File f(image, io::File::Mode::Read);
    unsigned char m[2];
    if (f.size() < offset + 1024 + 58)
        return false;
    f.read_at(offset + 1024 + 56, m, 2);
    return m[0] == 0x53 && m[1] == 0xEF;
}

} // namespace van::images::gpt
